//! Standalone syntax evidence. This query never supplies loader sites or closes coverage.
mod assign;
mod command;
mod destructure;
mod esm;
mod guest;
mod instance;
mod options;
mod preload;
mod rejection;
mod schemes;
use oxc_allocator::Allocator;
use oxc_ast::{
    AstKind,
    ast::{Argument, BindingPattern, Expression, VariableDeclarationKind},
};
use oxc_parser::Parser;
use oxc_semantic::SemanticBuilder;
use oxc_span::{GetSpan, SourceType, Span};
use oxc_syntax::symbol::{SymbolFlags, SymbolId};
use std::collections::{HashMap, HashSet};
use std::fmt::{self, Write};

// Includes the frame, separators and trailing LF. No stdout until every
// row fits and the complete input has passed the extraction checks.
const MAX_OUTPUT: usize = 16 << 20;
const PREFIX: &str = r#"{"status":"parsed","coverage_closed":false,"uses":["#;
const SUFFIX: &str = "]}\n";
const MAX_USES: usize = 1024;

struct Name<'s> {
    raw: &'s str,
    span: Span,
}

#[derive(Clone, Copy)]
struct Alias {
    export: Option<Span>,
    declaration: Span,
    binding: Span,
    literal: Span,
    reason: Option<&'static str>,
}

struct ArgumentSite {
    span: Span,
    spread: bool,
}

#[derive(Clone, Copy)]
enum Invocation {
    Call,
    New,
}

enum Target<'s> {
    Constructor(Name<'s>),
    Method(Name<'s>, Name<'s>),
}

struct CallSite {
    kind: Invocation,
    callee: Span,
    arguments: Vec<ArgumentSite>,
}

struct Site<'s> {
    destructured: bool,
    method: Option<Span>,
    command_line: Option<String>,
    schemes: Option<String>,
    options: Option<String>,
    assign_options: Option<String>,
    instance: Option<String>,
    web_contents_created: Option<String>,
    invocation: Option<CallSite>,
    span: Span,
    receiver: Span,
    alias: Option<Alias>,
    target: Result<Target<'s>, &'static str>,
}

fn scan(source: &str, esm: bool, limit: usize) -> Result<Vec<(u32, String)>, &'static str> {
    let arena = Allocator::default();
    let parsed = Parser::new(
        &arena,
        source,
        if esm {
            SourceType::mjs()
        } else {
            SourceType::cjs()
        },
    )
    .parse();
    if parsed.fatal_error || !parsed.diagnostics.is_empty() {
        return Err("invalid");
    }
    let sem = SemanticBuilder::new()
        .with_check_syntax_error(true)
        .with_build_nodes(true)
        .build(&parsed.program);
    if !sem.diagnostics.is_empty() {
        return Err("invalid");
    }
    let scoping = sem.semantic.scoping();
    let mut wrapper = false;
    if !esm {
        for name in ["require", "module", "exports", "__filename", "__dirname"] {
            if let Some(sym) = scoping.get_binding(scoping.root_scope_id(), name.into()) {
                if scoping
                    .symbol_flags(sym)
                    .intersects(SymbolFlags::BlockScopedVariable | SymbolFlags::Class)
                {
                    return Err("invalid");
                }
                wrapper = true;
            }
        }
    }
    let nodes = sem.semantic.nodes();
    // Deliberately whole-file. Even a strict eval could assign to the wrapper.
    let dynamic = nodes.iter().any(|node| match node.kind() {
        AstKind::WithStatement(_) => true,
        AstKind::IdentifierReference(id) => id.name == "eval" || id.name == "Function",
        _ => false,
    });
    // A name match only retains diagnostics. Attribution requires the same SymbolId.
    let mut constants = schemes::Constants::new();
    for node in nodes.iter() {
        if let AstKind::VariableDeclarator(d) = node.kind()
            && let Some(AstKind::VariableDeclaration(parent)) =
                nodes.ancestors(node.id()).next().map(|n| n.kind())
            && parent.kind == VariableDeclarationKind::Const
            && let BindingPattern::BindingIdentifier(b) = &d.id
            && let Some(sym) = b.symbol_id.get()
            && let Some(Expression::StringLiteral(l)) = &d.init
        {
            constants.insert(sym, (d.span, b.span, l.span));
        }
    }
    let mut aliases: HashMap<SymbolId, Option<Alias>> = HashMap::new();
    let mut spellings = HashSet::new();
    let mut exports: HashMap<SymbolId, Option<Alias>> = HashMap::new();
    let mut locals = HashSet::new();
    let mut imported_names = HashMap::new();
    let mut declaration_loads = HashMap::new();
    for node in nodes.iter() {
        if esm {
            if let AstKind::ImportDeclaration(d) = node.kind() {
                esm::collect(d, source, &mut exports, &mut imported_names, &mut locals)?;
            }
            continue;
        }
        if let AstKind::IdentifierReference(id) = node.kind() {
            let r = id.reference_id.get().map(|rid| scoping.get_reference(rid));
            if (id.name == "require" && r.is_none_or(|r| r.is_write() && r.symbol_id().is_none()))
                || (id.name == "arguments" && r.is_none_or(|r| r.symbol_id().is_none()))
            {
                wrapper = true;
            }
        }
        let AstKind::CallExpression(load) = node.kind() else {
            continue;
        };
        let Expression::Identifier(loader) = load.callee.without_parentheses() else {
            continue;
        };
        if loader.name != "require" {
            continue;
        }
        let Some(Argument::StringLiteral(lit)) = load.arguments.first() else {
            continue;
        };
        if lit.value != "electron" {
            continue;
        }

        // Preserve a diagnostic for simple alternatives without evaluating either branch.
        let mut parents = nodes.ancestors(node.id()).map(|n| n.kind());
        let mut crossed_chain = false;
        let next = parents.find(|k| {
            if matches!(k, AstKind::ChainExpression(_)) {
                crossed_chain = true;
                return false;
            }
            !matches!(
                k,
                AstKind::ConditionalExpression(_)
                    | AstKind::LogicalExpression(_)
                    | AstKind::ParenthesizedExpression(_)
                    | AstKind::SequenceExpression(_)
            )
        });
        let Some(AstKind::VariableDeclarator(d)) = next else {
            continue;
        };
        let Some(AstKind::VariableDeclaration(decl)) = parents.next() else {
            continue;
        };
        let destructured = !matches!(d.id, BindingPattern::BindingIdentifier(_));
        if crossed_chain && !destructured {
            continue;
        }
        // A second matching load makes every alias for this declarator
        // ambiguous. Further alternatives cannot change that result. Avoid
        // multiplying the size of a pattern by its number of alternatives.
        let seen = declaration_loads.entry(d.span.start).or_insert(0u8);
        if *seen == 2 {
            continue;
        }
        *seen += 1;
        let (keys, simple) = destructure::keys(&d.id, source);
        for binding in d.id.get_binding_identifiers() {
            let export = keys.get(&binding.span.start).copied();
            let (aliases, spellings) = if destructured {
                (&mut exports, &mut locals)
            } else {
                (&mut aliases, &mut spellings)
            };
            let Some(symbol) = binding.symbol_id.get() else {
                return Err("unread");
            };
            spellings.insert(binding.name.as_str());
            let reference = loader.reference_id.get().map(|r| scoping.get_reference(r));
            let reason = if reference.is_none() {
                Some("wrapper_unknown")
            } else if reference.is_some_and(|r| r.symbol_id().is_some()) {
                Some("shadowed_require")
            } else if decl.kind != VariableDeclarationKind::Const {
                Some("mutable_binding")
            } else if decl.declarations.len() != 1
                || d.init.as_ref().map(GetSpan::span) != Some(load.span)
                || load.optional
                || load.arguments.len() != 1
                || !matches!(load.callee, Expression::Identifier(_))
            {
                Some("ambiguous_initializer")
            } else if destructured && (!simple || export.is_none()) {
                Some("complex_pattern")
            } else if [loader.span, binding.span, lit.span]
                .iter()
                .any(|s| s.source_text(source).contains('\\'))
            {
                Some("escaped_spelling")
            } else {
                None
            };
            let alias = Alias {
                export,
                declaration: decl.span,
                binding: binding.span,
                literal: lit.span,
                reason,
            };
            aliases
                .entry(symbol)
                .and_modify(|a| *a = None)
                .or_insert(Some(alias));
        }
    }

    let helpers = preload::Helpers::new(&sem.semantic, esm);
    // Collect hazards before emitting any records, including writes after a use.
    // Oxc's symbol_is_mutated short-circuits for const. Inspect individual writes.
    let mut hazards = HashMap::new();
    // The first recorded escape can mask a later member write. Preserve
    // existing reasons but veto callback evidence for any written app alias.
    let mut app_written = false;
    let mut written_cjs = HashSet::new();
    for node in nodes.iter() {
        let AstKind::IdentifierReference(id) = node.kind() else {
            continue;
        };
        let Some(rid) = id.reference_id.get() else {
            continue;
        };
        let r = scoping.get_reference(rid);
        if r.is_write()
            && let Some(s) = r.symbol_id()
        {
            constants.remove(&s);
        }
        let Some(sym) = r
            .symbol_id()
            .filter(|s| aliases.contains_key(s) || exports.contains_key(s))
        else {
            continue;
        };
        if (!esm || imported_names.get(&sym).is_some_and(|key| key == "app"))
            && (r.is_write()
                || instance::write_through(id.span, nodes.ancestors(node.id()).map(|n| n.kind())))
        {
            if esm {
                app_written = true;
            } else {
                written_cjs.insert(sym);
            }
        }
        if r.is_write() {
            hazards.insert(sym, "binding_write");
            continue;
        }
        let mut object = id.span;
        let mut saw_member = false;
        for parent in nodes.ancestors(node.id()).map(|n| n.kind()) {
            match parent {
                AstKind::StaticMemberExpression(m) if m.object.span() == object => {
                    saw_member = true;
                    object = m.span
                }
                AstKind::ComputedMemberExpression(m) if m.object.span() == object => {
                    saw_member = true;
                    object = m.span
                }
                AstKind::ChainExpression(e) => object = e.span,
                AstKind::ParenthesizedExpression(e) => object = e.span,
                _ => {
                    let write = match parent {
                        AstKind::AssignmentExpression(a) => a.left.span() == object,
                        AstKind::AssignmentTargetWithDefault(t) => t.binding.span() == object,
                        AstKind::AssignmentTargetRest(_)
                        | AstKind::UpdateExpression(_)
                        | AstKind::ArrayAssignmentTarget(_)
                        | AstKind::AssignmentTargetPropertyProperty(_) => true,
                        AstKind::UnaryExpression(u) => u.operator.is_delete(),
                        AstKind::ForOfStatement(f) => f.left.span() == object,
                        AstKind::ForInStatement(f) => f.left.span() == object,
                        _ => false,
                    };
                    if write {
                        hazards.entry(sym).or_insert("member_write");
                    } else if !saw_member
                        && !(esm
                            && matches!(parent,AstKind::NewExpression(e) if e.callee.span()==object))
                    {
                        hazards.entry(sym).or_insert("namespace_escape");
                    }
                    break;
                }
            }
        }
    }
    if esm {
        // A write through a second local name for the same imported key
        // also invalidates evidence for that key.
        let unsafe_keys: HashSet<_> = imported_names
            .iter()
            .filter_map(|(sym, key)| hazards.contains_key(sym).then_some(key))
            .collect();
        for (sym, key) in &imported_names {
            if unsafe_keys.contains(key) {
                hazards.entry(*sym).or_insert("export_hazard");
            }
        }
    }
    let mut assigns = assign::Cache::default();
    let mut sites = Vec::new();
    let mut budget = MAX_USES;
    let mut remaining = limit
        .checked_sub(PREFIX.len() + SUFFIX.len())
        .ok_or("resource")?;
    // Independent passes preserve existing namespace diagnostics even
    // when two scopes use the same spelling for different binding forms.
    for (destructured, aliases, spellings) in
        [(false, &aliases, &spellings), (true, &exports, &locals)]
    {
        for node in nodes.iter() {
            let AstKind::IdentifierReference(id) = node.kind() else {
                continue;
            };
            if !spellings.contains(id.name.as_str()) {
                continue;
            }
            budget = budget.checked_sub(1).ok_or("resource")?;
            let symbol = id
                .reference_id
                .get()
                .and_then(|r| scoping.get_reference(r).symbol_id());
            let candidate = symbol.and_then(|sym| aliases.get(&sym));
            let alias = candidate.copied().flatten();
            let mut escaped = id.span.source_text(source).contains('\\');
            let mut span = id.span;
            let mut optional = false;
            let mut computed = false;
            let mut parents = nodes.ancestors(node.id()).map(|n| n.kind()).peekable();
            let mut method = None;
            let mut names = [None, None];
            for slot in names.iter_mut().take(if destructured { 1 } else { 2 }) {
                match parents.peek() {
                    Some(AstKind::StaticMemberExpression(m)) if m.object.span() == span => {
                        method = Some(m.property.span);
                        let raw = m.property.span.source_text(source);
                        // Reject escapes and any discrepancy between token and parsed name.
                        // Only unchanged, JSON-safe UTF-8 identifier tokens reach the writer.
                        if raw != m.property.name.as_str()
                            || raw.bytes().any(|b| b < 0x20 || matches!(b, b'"' | b'\\'))
                        {
                            escaped = true;
                        } else {
                            *slot = Some(Name {
                                raw,
                                span: m.property.span,
                            });
                        }
                        optional |= m.optional;
                        span = m.span;
                    }
                    Some(AstKind::ComputedMemberExpression(m)) if m.object.span() == span => {
                        method = Some(m.expression.span());
                        computed = true;
                        span = m.span;
                    }
                    _ => {
                        break;
                    }
                }
                parents.next();
            }
            // The parent must invoke this precise expression as its callee.
            // A receiver inside an argument gets its own row, never the outer invocation.
            let invocation = match parents.peek() {
                Some(AstKind::CallExpression(call)) if call.callee.span() == span => {
                    optional |= call.optional;
                    Some((Invocation::Call, call.span, &call.arguments))
                }
                Some(AstKind::NewExpression(new)) if new.callee.span() == span => {
                    Some((Invocation::New, new.span, &new.arguments))
                }
                _ => None,
            }
            .map(|(kind, whole, args)| {
                let callee = span;
                span = whole;
                CallSite {
                    kind,
                    callee,
                    arguments: args
                        .iter()
                        .map(|arg| ArgumentSite {
                            span: arg.span(),
                            spread: matches!(arg, Argument::SpreadElement(_)),
                        })
                        .collect(),
                }
            });

            let reason = if candidate.is_none() {
                Some("shadowed_alias")
            } else if alias.is_none() {
                Some("ambiguous_initializer")
            } else if dynamic {
                Some("dynamic_scope")
            } else if wrapper {
                Some("wrapper_unknown")
            } else if let Some(reason) = alias.and_then(|a| a.reason) {
                Some(reason)
            } else if let Some(reason) = symbol.and_then(|sym| hazards.get(&sym)) {
                Some(*reason)
            } else if !esm && alias.is_some_and(|a| a.declaration.end > id.span.start) {
                Some("before_declaration")
            } else if computed {
                Some("computed")
            } else if escaped {
                Some("escaped_spelling")
            } else if optional {
                Some("optional")
            } else {
                None
            };
            let command_receiver = match &names {
                [Some(a), Some(line)]
                    if reason.is_none()
                        && a.raw == "app"
                        && line.raw == "commandLine"
                        && invocation.is_none() =>
                {
                    Some((a.span, line.span))
                }
                _ => None,
            };

            let escaped_app_on = esm
                && destructured
                && reason == Some("namespace_escape")
                && !optional
                && !computed
                && !escaped
                && alias
                    .and_then(|a| a.export)
                    .is_some_and(|key| key.source_text(source) == "app")
                && matches!(&names,[Some(method),None] if method.raw=="on");
            let target = match (reason, invocation.as_ref(), names) {
                (None, call, names) if destructured => {
                    match (call, names, alias.and_then(|a| a.export)) {
                        (Some(call), [None, None], Some(key))
                            if esm
                                && matches!(call.kind, Invocation::New)
                                && key.source_text(source) == "BrowserWindow" =>
                        {
                            if call.callee.end == span.end {
                                Err("implicit_arguments")
                            } else {
                                Ok(Target::Constructor(Name {
                                    raw: "BrowserWindow",
                                    span: key,
                                }))
                            }
                        }
                        (Some(call), [Some(member), None], Some(key))
                            if matches!(call.kind, Invocation::Call) =>
                        {
                            let token = key.source_text(source);
                            let raw = if token.starts_with(['"', char::from(39)]) {
                                &token[1..token.len() - 1]
                            } else {
                                token
                            };
                            Ok(Target::Method(Name { raw, span: key }, member))
                        }
                        _ => Err("noncall"),
                    }
                }
                (Some(why), _, _) => Err(why),
                (None, Some(call), names) => match (call.kind, names) {
                    (Invocation::New, _) if call.callee.end == span.end => {
                        Err("implicit_arguments")
                    }
                    (Invocation::New, [Some(owner), None]) => Ok(Target::Constructor(owner)),
                    (Invocation::New, _) => Err("constructor_chain"),
                    (Invocation::Call, [Some(owner), Some(member)]) => {
                        Ok(Target::Method(owner, member))
                    }
                    _ => Err("noncall"),
                },
                _ => Err("noncall"),
            };
            let app_on = matches!(&target, Ok(Target::Method(a,m)) if a.raw=="app" && m.raw=="on");
            let web_contents_created = if (app_on || escaped_app_on)
                && !app_written
                && !symbol.is_some_and(|s| written_cjs.contains(&s))
                && let Some(AstKind::CallExpression(call)) = parents.peek()
                && call.span == span
            {
                instance::contents(&sem.semantic, source, call, &mut budget)?
            } else {
                None
            };
            let instance = match &target {
                Ok(Target::Constructor(owner)) if owner.raw == "BrowserWindow" => {
                    instance::evidence(&sem.semantic, source, span, parents.clone(), &mut budget)?
                }
                _ => None,
            };
            let mut assign_options = None;
            let options = match (&target, parents.peek()) {
                (Ok(Target::Constructor(owner)), Some(AstKind::NewExpression(new)))
                    if owner.raw == "BrowserWindow" =>
                {
                    match new.arguments.first() {
                        Some(Argument::Identifier(_)) => {
                            assign_options = assigns.evidence(
                                &sem.semantic,
                                source,
                                new,
                                &helpers,
                                &mut budget,
                            )?;
                            None
                        }
                        Some(Argument::ObjectExpression(obj)) => {
                            Some(options::evidence(obj, source, &helpers)?)
                        }
                        _ => None,
                    }
                }
                _ => None,
            };
            let schemes = match (&target, parents.peek()) {
                (Ok(Target::Method(owner, member)), Some(AstKind::CallExpression(call)))
                    if owner.raw == "protocol" && member.raw == "registerSchemesAsPrivileged" =>
                {
                    Some(
                        schemes::Evidence {
                            source,
                            constants: &constants,
                            scope: scoping,
                        }
                        .extract(&call.arguments)?,
                    )
                }
                _ => None,
            };
            // Look beyond the baseline two-property row only for this exact receiver.
            let command_line = command_receiver
                .and_then(|(app, line)| {
                    let AstKind::StaticMemberExpression(m) = parents.next()? else {
                        return None;
                    };
                    if m.optional
                        || m.object.span() != span
                        || !matches!(
                            m.property.span.source_text(source),
                            "appendSwitch" | "appendArgument"
                        )
                    {
                        return None;
                    }
                    let AstKind::CallExpression(call) = parents.next()? else {
                        return None;
                    };
                    if call.optional || call.callee.span() != m.span {
                        return None;
                    }
                    if call.arguments.len() > command::ARG_LIMIT {
                        return Some(Err("resource"));
                    }
                    Some(Ok(command::evidence(
                        call,
                        span,
                        app,
                        line,
                        m.property.span,
                        source,
                    )))
                })
                .transpose()?;
            let site = Site {
                destructured,
                method,
                command_line,
                schemes,
                options,
                assign_options,
                instance,
                web_contents_created,
                invocation,
                span,
                receiver: id.span,
                alias,
                target,
            };
            if !sites.is_empty() {
                remaining = remaining.checked_sub(1).ok_or("resource")?;
            }
            let mut row = Row {
                bytes: String::new(),
                limit: remaining,
            };
            encode(&mut row, &site, esm).map_err(|_| "resource")?;
            remaining -= row.bytes.len();
            sites.push((site.span.start, row.bytes));
        }
    }
    sites.sort_by_key(|(start, _)| *start);
    Ok(sites)
}

struct Row {
    bytes: String,
    limit: usize,
}
impl fmt::Write for Row {
    fn write_str(&mut self, s: &str) -> fmt::Result {
        if s.len() > self.limit - self.bytes.len() {
            return Err(fmt::Error);
        }
        self.bytes.try_reserve(s.len()).map_err(|_| fmt::Error)?;
        self.bytes.push_str(s);
        Ok(())
    }
}

fn encode(row: &mut Row, site: &Site<'_>, esm: bool) -> fmt::Result {
    macro_rules! field {
        ($($arg:tt)*) => { write!(row,$($arg)*)? };
    }
    let range =
        |s: Option<Span>| s.map_or_else(|| "null".into(), |s| format!("[{},{}]", s.start, s.end));
    field!(
        r#"{{"start":{},"end":{},"literal":{},"declaration_span":{},"binding_span":{},"receiver_span":{},"#,
        site.span.start,
        site.span.end,
        range(site.alias.map(|a| a.literal)),
        range(site.alias.map(|a| a.declaration)),
        range(site.alias.map(|a| a.binding)),
        range(Some(site.receiver))
    );
    if esm {
        field!(
            r#""esm_named":true,"export_span":{},"method_span":{},"#,
            range(site.alias.and_then(|a| a.export)),
            range(site.method)
        );
    } else if site.destructured {
        field!(
            r#""destructured":true,"export_span":{},"method_span":{},"#,
            range(site.alias.and_then(|a| a.export)),
            range(site.method)
        );
    }
    if let Some(call) = &site.invocation {
        field!(
            r#""invocation":"{}","callee_span":{},"arguments":["#,
            match call.kind {
                Invocation::New => "new",
                Invocation::Call => "call",
            },
            range(Some(call.callee))
        );
        for (index, arg) in call.arguments.iter().enumerate() {
            if index != 0 {
                field!(",");
            }
            field!(
                r#"{{"span":{},"spread":{},"value":"unknown"}}"#,
                range(Some(arg.span)),
                arg.spread
            );
        }
        field!("],");
    } else {
        field!(r#""invocation":null,"callee_span":null,"arguments":null,"#);
    }
    field!(
        r#""options":{},"#,
        site.options.as_deref().unwrap_or("null")
    );
    if let Some(data) = &site.assign_options {
        field!(r#""assign_options":{data},"#);
    }
    if let Some(data) = &site.command_line {
        field!(r#""command_line":{data},"#);
    }
    if let Some(data) = &site.schemes {
        field!(r#""schemes":{data},"#);
    }
    match &site.target {
        Err(reason) => field!(
            r#""disposition":"unresolved","reason":"{reason}","owner":null,"member":null,"owner_span":null,"member_span":null"#
        ),
        Ok(Target::Constructor(owner)) => field!(
            r#""disposition":"attributed","reason":null,"owner":"{}","member":null,"owner_span":[{},{}],"member_span":null"#,
            owner.raw,
            owner.span.start,
            owner.span.end
        ),
        Ok(Target::Method(owner, member)) => field!(
            r#""disposition":"attributed","reason":null,"owner":"{}","member":".{}","owner_span":[{},{}],"member_span":[{},{}]"#,
            owner.raw,
            member.raw,
            owner.span.start,
            owner.span.end,
            member.span.start,
            member.span.end
        ),
    }

    if let Some(data) = &site.instance {
        field!(r#","instance":{data}"#);
    }
    if let Some(data) = &site.web_contents_created {
        field!(r#","web_contents_created":{data}"#);
    }
    row.write_char('}')
}

pub(super) fn emit_error(status: &str) -> u8 {
    println!(r#"{{"status":"{status}","coverage_closed":false,"uses":[]}}"#);
    if status == "resource" { 2 } else { 1 }
}
pub(super) fn query(source: &str, esm: bool) -> u8 {
    match scan(source, esm, MAX_OUTPUT) {
        Err(status) => emit_error(status),
        Ok(sites) => {
            print!("{PREFIX}");
            for (i, (_, row)) in sites.iter().enumerate() {
                if i != 0 {
                    print!(",");
                }
                print!("{row}");
            }
            print!("{SUFFIX}");
            0
        }
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn output_bound_includes_framing() {
        let src = "const ns=require('electron');ns.app.quit();ns.app.quit()";
        let rows = scan(src, false, MAX_OUTPUT).unwrap();
        assert_eq!(rows.len(), 2);
        let exact = PREFIX.len() + rows[0].1.len() + 1 + rows[1].1.len() + SUFFIX.len();
        assert_eq!(scan(src, false, exact).unwrap(), rows);
        assert_eq!(scan(src, false, exact - 1).unwrap_err(), "resource");
    }
}
