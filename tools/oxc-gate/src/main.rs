//! Vendored Oxc 0.163.0 semantic gate using oxc_semantic + with_check_syntax_error.
//! Checks CommonJS wrapper parameter redeclarations explicitly because Oxc parses
//! unwrapped source. Input is capped at 2 MiB (`DEFAULT_LIMIT` / `MAX_LIMIT`, matching
//! the measured ~27x peak RSS vs 64 MiB budget); `PARSER_MAX_BYTES` may only lower the
//! cap for tests. Never executes JavaScript.
mod uses;

use std::collections::{HashMap, HashSet};
use std::env;
use std::fs::OpenOptions;
use std::io::Read;
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::process::ExitCode;

use oxc_allocator::Allocator;
use oxc_ast::AstKind;
use oxc_ast::ast::{
    Argument, ChainElement, Expression, IdentifierReference, MemberExpression,
};
use oxc_ast_visit::Visit;
use oxc_parser::Parser;
use oxc_semantic::{ScopeId, Scoping, SemanticBuilder};
use oxc_span::SourceType;
use oxc_syntax::symbol::SymbolFlags;

const DEFAULT_LIMIT: u64 = 2 * 1024 * 1024;
const MAX_LIMIT: u64 = 2 * 1024 * 1024;
// Measured via `cc -E`: macOS 10.9.5 = 0x0004, Debian 13 Linux x86_64 = 04000 (0x0800).
#[cfg(target_os = "macos")]
const O_NONBLOCK: i32 = 0x0004;
#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
const O_NONBLOCK: i32 = 0x0800;
#[cfg(not(any(
    target_os = "macos",
    all(target_os = "linux", target_arch = "x86_64")
)))]
compile_error!("O_NONBLOCK value is unverified for this OS/arch target");
const CJS_WRAPPER_PARAMS: &[&str] = &["exports", "require", "module", "__filename", "__dirname"];

struct Site {
    kind: &'static str,
    binding: &'static str,
    start: u32,
    end: u32,
}

struct Collector<'a> {
    scoping: &'a Scoping,
    module_mode: bool,
    in_with_depth: u32,
    eval_var_scopes: HashSet<ScopeId>,
    eval_scope_cache: HashMap<ScopeId, bool>,
    sites: Vec<Site>,
}

struct DirectEvalScanner<'a> {
    scoping: &'a Scoping,
    eval_var_scopes: HashSet<ScopeId>,
}

impl<'a, 'b> Visit<'a> for DirectEvalScanner<'b> {
    fn enter_node(&mut self, node: AstKind<'a>) {
        if let AstKind::CallExpression(call) = node
            && !call.optional
            && let Expression::Identifier(id) = call.callee.without_parentheses()
            && id.name == "eval"
        {
            let Some(sid) = id
                .reference_id
                .get()
                .map(|rid| self.scoping.get_reference(rid).scope_id())
            else {
                self.eval_var_scopes.insert(self.scoping.root_scope_id());
                return;
            };
            if self.scoping.scope_flags(sid).is_strict_mode() {
                return;
            }
            let mut cur = sid;
            loop {
                if self.scoping.scope_flags(cur).is_var() {
                    self.eval_var_scopes.insert(cur);
                    break;
                }
                match self.scoping.scope_parent_id(cur) {
                    Some(parent) => cur = parent,
                    None => {
                        self.eval_var_scopes.insert(cur);
                        break;
                    }
                }
            }
        }
    }
}

const GLOBAL_NAMES: &[&str] = &["globalThis", "window", "self", "global"];

fn matches_indirect_expr<'a>(
    expr: &'a Expression<'a>,
    base_pred: fn(&Expression<'_>) -> bool,
) -> bool {
    let mut stack = vec![expr];
    while let Some(cur) = stack.pop() {
        let inner = cur.without_parentheses();
        if base_pred(inner) {
            return true;
        }
        match inner {
            Expression::SequenceExpression(seq) => {
                if let Some(last) = seq.expressions.last() {
                    stack.push(last);
                }
            }
            Expression::ConditionalExpression(cond) => {
                stack.push(&cond.consequent);
                stack.push(&cond.alternate);
            }
            Expression::LogicalExpression(log) => {
                stack.push(&log.left);
                stack.push(&log.right);
            }
            Expression::AssignmentExpression(assign) => {
                stack.push(&assign.right);
            }
            _ => {}
        }
    }
    false
}

fn is_global_receiver(expr: &Expression<'_>) -> bool {
    let mut stack = vec![expr];
    while let Some(cur) = stack.pop() {
        let inner = cur.without_parentheses();
        match inner {
            Expression::Identifier(id) => {
                if GLOBAL_NAMES.contains(&id.name.as_str()) {
                    return true;
                }
            }
            Expression::SequenceExpression(seq) => {
                if let Some(last) = seq.expressions.last() {
                    stack.push(last);
                }
            }
            Expression::ConditionalExpression(cond) => {
                stack.push(&cond.consequent);
                stack.push(&cond.alternate);
            }
            Expression::LogicalExpression(log) => {
                stack.push(&log.left);
                stack.push(&log.right);
            }
            Expression::AssignmentExpression(assign) => {
                stack.push(&assign.right);
            }
            _ => {
                if let Some((mem, _)) = unwrap_member(inner)
                    && mem_prop_in(mem, GLOBAL_NAMES)
                {
                    stack.push(mem.object());
                }
            }
        }
    }
    false
}

fn unwrap_member<'a>(expr: &'a Expression<'a>) -> Option<(&'a MemberExpression<'a>, bool)> {
    let inner = expr.without_parentheses();
    match inner {
        Expression::ChainExpression(ch) => match &ch.expression {
            ChainElement::TSNonNullExpression(nn) => {
                unwrap_member(&nn.expression).map(|(m, _)| (m, true))
            }
            el => el.as_member_expression().map(|m| (m, true)),
        },
        _ => inner.as_member_expression().map(|m| (m, false)),
    }
}

fn is_ident_named(expr: &Expression<'_>, names: &[&str]) -> bool {
    matches!(expr.without_parentheses(), Expression::Identifier(id) if names.contains(&id.name.as_str()))
}

fn mem_prop_eq(mem: &MemberExpression<'_>, name: &str) -> bool {
    mem.static_property_name().and_then(|s| s.as_str()) == Some(name)
}

fn mem_prop_in(mem: &MemberExpression<'_>, names: &[&str]) -> bool {
    mem.static_property_name()
        .and_then(|s| s.as_str())
        .is_some_and(|p| names.contains(&p))
}

fn is_ident_or_global_member(expr: &Expression<'_>, names: &[&str]) -> bool {
    let mut stack = vec![expr];
    while let Some(cur) = stack.pop() {
        let inner = cur.without_parentheses();
        match inner {
            Expression::SequenceExpression(seq) => {
                if let Some(last) = seq.expressions.last() {
                    stack.push(last);
                }
            }
            Expression::ConditionalExpression(cond) => {
                stack.push(&cond.consequent);
                stack.push(&cond.alternate);
            }
            Expression::LogicalExpression(log) => {
                stack.push(&log.left);
                stack.push(&log.right);
            }
            Expression::AssignmentExpression(assign) => {
                stack.push(&assign.right);
            }
            _ => {
                if is_ident_named(inner, names) {
                    return true;
                }
                if let Some((mem, _)) = unwrap_member(inner)
                    && mem_prop_in(mem, names)
                    && is_global_receiver(mem.object())
                {
                    return true;
                }
            }
        }
    }
    false
}

fn is_require_owner(expr: &Expression<'_>) -> bool {
    let mut stack = vec![expr];
    while let Some(cur) = stack.pop() {
        let inner = cur.without_parentheses();
        match inner {
            Expression::SequenceExpression(seq) => {
                if let Some(last) = seq.expressions.last() {
                    stack.push(last);
                }
            }
            Expression::ConditionalExpression(cond) => {
                stack.push(&cond.consequent);
                stack.push(&cond.alternate);
            }
            Expression::LogicalExpression(log) => {
                stack.push(&log.left);
                stack.push(&log.right);
            }
            Expression::AssignmentExpression(assign) => {
                stack.push(&assign.right);
            }
            Expression::Identifier(id) => {
                let s = id.name.as_str();
                if s == "module" || GLOBAL_NAMES.contains(&s) {
                    return true;
                }
            }
            _ => {
                if let Some((mem, _)) = unwrap_member(inner) {
                    if mem_prop_in(mem, GLOBAL_NAMES) && is_global_receiver(mem.object()) {
                        return true;
                    }
                    if mem_prop_eq(mem, "module") && is_global_receiver(mem.object()) {
                        return true;
                    }
                    if mem_prop_eq(mem, "mainModule")
                        && is_ident_or_global_member(mem.object(), &["process"])
                    {
                        return true;
                    }
                    if mem_prop_eq(mem, "main")
                        && is_ident_or_global_member(mem.object(), &["require"])
                    {
                        return true;
                    }
                    if mem_prop_eq(mem, "parent")
                        && is_ident_or_global_member(mem.object(), &["module"])
                    {
                        return true;
                    }
                }
            }
        }
    }
    false
}

fn is_require_like_base(expr: &Expression<'_>) -> bool {
    if is_ident_named(expr, &["require"]) {
        return true;
    }
    let Some((mem, _)) = unwrap_member(expr) else {
        return false;
    };
    mem_prop_eq(mem, "require") && is_require_owner(mem.object())
}

fn is_require_resolve_base(expr: &Expression<'_>) -> bool {
    let Some((mem, _)) = unwrap_member(expr) else {
        return false;
    };
    if mem_prop_eq(mem, "resolve") && matches_indirect_expr(mem.object(), is_require_like_base) {
        return true;
    }
    if mem_prop_eq(mem, "paths")
        && let Some((inner, _)) = unwrap_member(mem.object())
        && mem_prop_eq(inner, "resolve")
        && matches_indirect_expr(inner.object(), is_require_like_base)
    {
        return true;
    }
    false
}

fn matches_indirect_callee<'a>(
    expr: &'a Expression<'a>,
    base_pred: fn(&Expression<'_>) -> bool,
) -> bool {
    let mut stack = vec![expr];
    while let Some(cur) = stack.pop() {
        let inner = cur.without_parentheses();
        if base_pred(inner) {
            return true;
        }
        match inner {
            Expression::SequenceExpression(seq) => {
                if let Some(last) = seq.expressions.last() {
                    stack.push(last);
                }
            }
            Expression::ConditionalExpression(cond) => {
                stack.push(&cond.consequent);
                stack.push(&cond.alternate);
            }
            Expression::LogicalExpression(log) => {
                stack.push(&log.left);
                stack.push(&log.right);
            }
            Expression::AssignmentExpression(assign) => {
                stack.push(&assign.right);
            }
            _ => {
                if let Some((mem, _)) = unwrap_member(inner)
                    && mem_prop_in(mem, &["call", "apply", "bind"])
                {
                    stack.push(mem.object());
                }
            }
        }
    }
    false
}

fn is_eval_base(expr: &Expression<'_>) -> bool {
    is_ident_or_global_member(expr, &["eval"])
}

fn is_function_ctor_base(expr: &Expression<'_>) -> bool {
    is_ident_or_global_member(expr, &["Function"])
}

fn is_create_require_base(expr: &Expression<'_>) -> bool {
    if is_ident_named(expr, &["createRequire"]) {
        return true;
    }
    unwrap_member(expr).is_some_and(|(mem, _)| mem_prop_eq(mem, "createRequire"))
}

fn is_import_scripts_base(expr: &Expression<'_>) -> bool {
    is_ident_or_global_member(expr, &["importScripts"])
}

fn is_worker_ctor_base(expr: &Expression<'_>) -> bool {
    is_ident_or_global_member(expr, &["Worker", "SharedWorker"])
}

fn is_service_worker_obj(expr: &Expression<'_>) -> bool {
    let mut stack = vec![expr];
    while let Some(cur) = stack.pop() {
        let inner = cur.without_parentheses();
        match inner {
            Expression::SequenceExpression(seq) => {
                if let Some(last) = seq.expressions.last() {
                    stack.push(last);
                }
            }
            Expression::ConditionalExpression(cond) => {
                stack.push(&cond.consequent);
                stack.push(&cond.alternate);
            }
            Expression::LogicalExpression(log) => {
                stack.push(&log.left);
                stack.push(&log.right);
            }
            Expression::AssignmentExpression(assign) => {
                stack.push(&assign.right);
            }
            _ => {
                if let Some((sw, _)) = unwrap_member(inner)
                    && mem_prop_eq(sw, "serviceWorker")
                    && is_ident_or_global_member(sw.object(), &["navigator"])
                {
                    return true;
                }
            }
        }
    }
    false
}

fn is_service_worker_register(expr: &Expression<'_>) -> bool {
    let Some((reg, _)) = unwrap_member(expr) else {
        return false;
    };
    mem_prop_eq(reg, "register") && is_service_worker_obj(reg.object())
}

fn is_wrapped_reflect_method(expr: &Expression<'_>) -> bool {
    let mut stack = vec![expr];
    while let Some(cur) = stack.pop() {
        let inner = cur.without_parentheses();
        match inner {
            Expression::SequenceExpression(seq) => {
                if let Some(last) = seq.expressions.last() {
                    stack.push(last);
                }
            }
            Expression::ConditionalExpression(cond) => {
                stack.push(&cond.consequent);
                stack.push(&cond.alternate);
            }
            Expression::LogicalExpression(log) => {
                stack.push(&log.left);
                stack.push(&log.right);
            }
            Expression::AssignmentExpression(assign) => {
                stack.push(&assign.right);
            }
            _ => {
                if let Some((mem, _)) = unwrap_member(inner)
                    && mem_prop_in(mem, &["call", "apply", "bind"])
                    && (matches_indirect_callee(mem.object(), is_reflect_apply_base)
                        || matches_indirect_callee(mem.object(), is_reflect_construct_base))
                {
                    return true;
                }
            }
        }
    }
    false
}

fn is_reflect_apply_base(expr: &Expression<'_>) -> bool {
    let Some((mem, _)) = unwrap_member(expr) else {
        return false;
    };
    mem_prop_eq(mem, "apply") && is_ident_or_global_member(mem.object(), &["Reflect"])
}

fn is_reflect_construct_base(expr: &Expression<'_>) -> bool {
    let Some((mem, _)) = unwrap_member(expr) else {
        return false;
    };
    mem_prop_eq(mem, "construct") && is_ident_or_global_member(mem.object(), &["Reflect"])
}

impl<'a, 'b> Collector<'b> {
    fn in_eval_scope(&mut self, id: &IdentifierReference<'_>) -> bool {
        if self.eval_var_scopes.is_empty() {
            return false;
        }
        let Some(start) = id
            .reference_id
            .get()
            .map(|rid| self.scoping.get_reference(rid).scope_id())
        else {
            return true;
        };
        let mut path = Vec::new();
        let mut cur = start;
        let poisoned = loop {
            if let Some(&cached) = self.eval_scope_cache.get(&cur) {
                break cached;
            }
            if self.eval_var_scopes.contains(&cur) {
                break true;
            }
            path.push(cur);
            match self.scoping.scope_parent_id(cur) {
                Some(parent) => cur = parent,
                None => break false,
            }
        };
        for sid in path {
            self.eval_scope_cache.insert(sid, poisoned);
        }
        poisoned
    }

    fn require_binding(&mut self, id: &IdentifierReference<'_>) -> &'static str {
        if self.in_with_depth > 0 || self.in_eval_scope(id) {
            return "unresolved";
        }
        let shadowed = id
            .reference_id
            .get()
            .and_then(|rid| self.scoping.get_reference(rid).symbol_id())
            .is_some();
        if shadowed {
            "shadowed"
        } else if self.module_mode {
            "unresolved"
        } else {
            "bound"
        }
    }

    fn emit_callee_hazards(&mut self, callee: &Expression<'_>, start: u32, end: u32) {
        if matches_indirect_callee(callee, is_eval_base) {
            self.sites.push(Site {
                kind: "eval",
                binding: "unresolved",
                start,
                end,
            });
        }
        if matches_indirect_callee(callee, is_function_ctor_base) {
            self.sites.push(Site {
                kind: "function_ctor",
                binding: "unresolved",
                start,
                end,
            });
        }
        if matches_indirect_callee(callee, is_require_resolve_base) {
            self.sites.push(Site {
                kind: "require_resolve_opts",
                binding: "unresolved",
                start,
                end,
            });
        }
        if matches_indirect_callee(callee, is_require_like_base) {
            self.sites.push(Site {
                kind: "computed_require",
                binding: "unresolved",
                start,
                end,
            });
        }
        if matches_indirect_callee(callee, is_create_require_base) {
            self.sites.push(Site {
                kind: "create_require",
                binding: "unresolved",
                start,
                end,
            });
        }
        if matches_indirect_callee(callee, is_import_scripts_base) {
            self.sites.push(Site {
                kind: "import_scripts",
                binding: "unresolved",
                start,
                end,
            });
        }
        if matches_indirect_callee(callee, is_service_worker_register) {
            self.sites.push(Site {
                kind: "service_worker",
                binding: "unresolved",
                start,
                end,
            });
        }
    }

    fn push_import_like(
        &mut self,
        kind: &'static str,
        has_modifiers: bool,
        decl_start: u32,
        decl_end: u32,
        src_start: u32,
        src_end: u32,
    ) {
        if has_modifiers {
            self.sites.push(Site {
                kind,
                binding: "unresolved",
                start: decl_start,
                end: decl_end,
            });
        } else {
            self.sites.push(Site {
                kind,
                binding: "bound",
                start: src_start,
                end: src_end,
            });
        }
    }
}

impl<'a, 'b> Visit<'a> for Collector<'b> {
    fn enter_node(&mut self, node: AstKind<'a>) {
        match node {
            AstKind::CallExpression(call) => {
                let callee = call.callee.without_parentheses();
                if !call.optional
                    && let Expression::Identifier(id) = callee
                    && id.name == "require"
                    && call.arguments.len() == 1
                    && let Argument::StringLiteral(lit) = &call.arguments[0]
                {
                    let binding = self.require_binding(id);
                    self.sites.push(Site {
                        kind: "require",
                        binding,
                        start: lit.span.start,
                        end: lit.span.end,
                    });
                    return;
                }
                if let Some((mem, chained)) = unwrap_member(callee) {
                    if mem_prop_eq(mem, "resolve")
                        && matches_indirect_expr(mem.object(), is_require_like_base)
                    {
                        if !call.optional
                            && !chained
                            && !mem.optional()
                            && call.arguments.len() == 1
                            && let Argument::StringLiteral(lit) = &call.arguments[0]
                            && let Expression::Identifier(id) = mem.object().without_parentheses()
                            && id.name == "require"
                        {
                            let binding = self.require_binding(id);
                            self.sites.push(Site {
                                kind: "require_resolve",
                                binding,
                                start: lit.span.start,
                                end: lit.span.end,
                            });
                        } else {
                            self.sites.push(Site {
                                kind: "require_resolve_opts",
                                binding: "unresolved",
                                start: call.span.start,
                                end: call.span.end,
                            });
                        }
                        return;
                    }
                    if mem_prop_eq(mem, "paths")
                        && let Some((inner, _)) = unwrap_member(mem.object())
                        && mem_prop_eq(inner, "resolve")
                        && matches_indirect_expr(inner.object(), is_require_like_base)
                    {
                        self.sites.push(Site {
                            kind: "require_resolve_opts",
                            binding: "unresolved",
                            start: call.span.start,
                            end: call.span.end,
                        });
                        return;
                    }
                }
                let is_rapply = matches_indirect_callee(callee, is_reflect_apply_base);
                let is_rconstruct = matches_indirect_callee(callee, is_reflect_construct_base);
                if is_rapply || is_rconstruct {
                    let is_direct = !is_wrapped_reflect_method(callee)
                        && (matches_indirect_expr(callee, is_reflect_apply_base)
                            || matches_indirect_expr(callee, is_reflect_construct_base));
                    if !is_direct {
                        /* .call / .apply / .bind may shift target arg; fail closed. */
                        self.sites.push(Site {
                            kind: "eval",
                            binding: "unresolved",
                            start: call.span.start,
                            end: call.span.end,
                        });
                    } else if let Some(target) =
                        call.arguments.first().and_then(|a| a.as_expression())
                    {
                        self.emit_callee_hazards(target, call.span.start, call.span.end);
                        if is_rconstruct && matches_indirect_callee(target, is_worker_ctor_base) {
                            self.sites.push(Site {
                                kind: "worker",
                                binding: "unresolved",
                                start: call.span.start,
                                end: call.span.end,
                            });
                        }
                        if matches_indirect_callee(target, is_reflect_apply_base)
                            || matches_indirect_callee(target, is_reflect_construct_base)
                        {
                            self.sites.push(Site {
                                kind: "eval",
                                binding: "unresolved",
                                start: call.span.start,
                                end: call.span.end,
                            });
                        }
                    } else {
                        /* Missing or spread arg0 cannot be statically inspected; fail closed. */
                        self.sites.push(Site {
                            kind: "eval",
                            binding: "unresolved",
                            start: call.span.start,
                            end: call.span.end,
                        });
                    }
                }
                self.emit_callee_hazards(callee, call.span.start, call.span.end);
            }
            AstKind::TaggedTemplateExpression(tt) => {
                self.emit_callee_hazards(&tt.tag, tt.span.start, tt.span.end);
            }
            AstKind::NewExpression(new_expr) => {
                if matches_indirect_callee(&new_expr.callee, is_worker_ctor_base) {
                    self.sites.push(Site {
                        kind: "worker",
                        binding: "unresolved",
                        start: new_expr.span.start,
                        end: new_expr.span.end,
                    });
                }
                if matches_indirect_callee(&new_expr.callee, is_function_ctor_base) {
                    self.sites.push(Site {
                        kind: "function_ctor",
                        binding: "unresolved",
                        start: new_expr.span.start,
                        end: new_expr.span.end,
                    });
                }
                if matches_indirect_callee(&new_expr.callee, is_require_like_base) {
                    self.sites.push(Site {
                        kind: "computed_require",
                        binding: "unresolved",
                        start: new_expr.span.start,
                        end: new_expr.span.end,
                    });
                }
            }
            AstKind::WithStatement(with_stmt) => {
                self.in_with_depth += 1;
                self.sites.push(Site {
                    kind: "with_stmt",
                    binding: "unresolved",
                    start: with_stmt.span.start,
                    end: with_stmt.span.end,
                });
            }
            AstKind::ImportDeclaration(imp) => {
                self.push_import_like(
                    "import",
                    imp.with_clause.is_some() || imp.phase.is_some(),
                    imp.span.start,
                    imp.span.end,
                    imp.source.span.start,
                    imp.source.span.end,
                );
            }
            AstKind::ExportAllDeclaration(exp) => {
                self.push_import_like(
                    "export_from",
                    exp.with_clause.is_some(),
                    exp.span.start,
                    exp.span.end,
                    exp.source.span.start,
                    exp.source.span.end,
                );
            }
            AstKind::ExportFromDeclaration(exp) => {
                self.push_import_like(
                    "export_from",
                    exp.with_clause.is_some(),
                    exp.span.start,
                    exp.span.end,
                    exp.source.span.start,
                    exp.source.span.end,
                );
            }
            AstKind::ImportExpression(imp) => {
                let (start, end) = match &imp.source {
                    Expression::StringLiteral(lit)
                        if imp.options.is_none() && imp.phase.is_none() =>
                    {
                        (lit.span.start, lit.span.end)
                    }
                    _ => (imp.span.start, imp.span.end),
                };
                self.sites.push(Site {
                    kind: "dynamic_import",
                    binding: "unresolved",
                    start,
                    end,
                });
            }
            _ => {}
        }
    }

    fn leave_node(&mut self, node: AstKind<'a>) {
        if matches!(node, AstKind::WithStatement(_)) && self.in_with_depth > 0 {
            self.in_with_depth -= 1;
        }
    }
}

fn emit(status: &str, sites: &[Site]) {
    print!("{{\"status\":\"{status}\",\"sites\":[");
    for (i, s) in sites.iter().enumerate() {
        if i > 0 {
            print!(",");
        }
        print!(
            "{{\"kind\":\"{}\",\"binding\":\"{}\",\"start\":{},\"end\":{}}}",
            s.kind, s.binding, s.start, s.end
        );
    }
    println!("]}}");
}

fn check_cjs_wrapper(scoping: &Scoping) -> Option<&'static str> {
    let root = scoping.root_scope_id();
    for name in CJS_WRAPPER_PARAMS {
        if let Some(sym_id) = scoping.get_binding(root, (*name).into()) {
            let flags = scoping.symbol_flags(sym_id);
            if flags.intersects(SymbolFlags::BlockScopedVariable | SymbolFlags::Class) {
                return Some("invalid");
            }
            if flags.contains(SymbolFlags::FunctionScopedVariable) {
                return Some("unread");
            }
        }
    }
    None
}

fn read_source(path: &std::ffi::OsStr) -> Result<Vec<u8>, &'static str> {
    let limit = match env::var_os("PARSER_MAX_BYTES") {
        Some(os) => match os.to_str().and_then(|s| s.parse::<u64>().ok()) {
            Some(v) if v <= MAX_LIMIT => v,
            _ => return Err("resource"),
        },
        None => DEFAULT_LIMIT,
    };
    let mut file = OpenOptions::new()
        .read(true)
        .custom_flags(O_NONBLOCK)
        .open(path)
        .map_err(|_| "unread")?;
    let meta = file.metadata().map_err(|_| "unread")?;
    if !meta.file_type().is_file() || meta.size() > limit {
        return Err("resource");
    }
    let mut bytes = Vec::with_capacity(meta.size() as usize);
    file.by_ref()
        .take(limit + 1)
        .read_to_end(&mut bytes)
        .map_err(|_| "unread")?;
    if bytes.len() as u64 > limit {
        return Err("resource");
    }
    Ok(bytes)
}

fn loaders(source: &str, module_mode: bool) -> u8 {
    let allocator = Allocator::default();
    let mode = if module_mode {
        SourceType::mjs()
    } else {
        SourceType::cjs()
    };
    let parsed = Parser::new(&allocator, source, mode).parse();
    if parsed.fatal_error || !parsed.diagnostics.is_empty() {
        emit("invalid", &[]);
        return 1;
    }
    let sem = SemanticBuilder::new()
        .with_check_syntax_error(true)
        .build(&parsed.program);
    if !sem.diagnostics.is_empty() {
        emit("invalid", &[]);
        return 1;
    }
    let scoping = sem.semantic.scoping();
    if !module_mode
        && let Some(status) = check_cjs_wrapper(scoping)
    {
        emit(status, &[]);
        return 1;
    }
    let mut eval_var_scopes = HashSet::new();
    if !module_mode {
        let mut eval_scan = DirectEvalScanner {
            scoping,
            eval_var_scopes: HashSet::new(),
        };
        eval_scan.visit_program(&parsed.program);
        eval_var_scopes = eval_scan.eval_var_scopes;
    }
    let mut collector = Collector {
        scoping,
        module_mode,
        in_with_depth: 0,
        eval_var_scopes,
        eval_scope_cache: HashMap::new(),
        sites: Vec::new(),
    };
    collector.visit_program(&parsed.program);
    collector
        .sites
        .sort_by_key(|s| (s.start, s.end, s.kind));
    emit("complete", &collector.sites);
    0
}

fn run_loaders() -> u8 {
    // Keep the legacy argument decoder and input failure mapping unchanged.
    let args: Vec<String> = env::args().collect();
    if args.len() != 3 || (args[2] != "script" && args[2] != "module") {
        emit("resource", &[]);
        return 2;
    }
    let Ok(bytes) = read_source(args[1].as_ref()) else {
        emit("resource", &[]);
        return 2;
    };
    let Ok(source) = std::str::from_utf8(&bytes) else {
        emit("resource", &[]);
        return 2;
    };
    loaders(source, args[2] == "module")
}

fn run_uses(path: &std::ffi::OsStr, mode: &std::ffi::OsStr) -> u8 {
    if mode != "script" && mode != "module" {
        return uses::emit_error("resource");
    }
    let bytes = match read_source(path) {
        Ok(bytes) => bytes,
        Err(status) => return uses::emit_error(status),
    };
    let Ok(source) = std::str::from_utf8(&bytes) else {
        return uses::emit_error("unread");
    };
    uses::query(source, mode == "module")
}

fn main() -> ExitCode {
    let args: Vec<_> = env::args_os().collect();
    if args.len() == 4 && args[3] == "--uses" {
        ExitCode::from(run_uses(&args[1], &args[2]))
    } else {
        ExitCode::from(run_loaders())
    }
}
