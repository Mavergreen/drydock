// Only the helper binding has semantic provenance. Neither __dirname nor
// the receiver of .join is interpreted, and no path is constructed here.
use super::options::span;
use oxc_ast::{
    AstKind,
    ast::{Argument, Expression, Statement},
};
use oxc_semantic::Semantic;
use oxc_span::Span;
use oxc_syntax::symbol::SymbolId;
use std::collections::HashSet;

const LIMIT: u32 = 4096;

fn identifier(raw: &str) -> bool {
    !raw.is_empty()
        && raw.bytes().enumerate().all(|(i, b)| {
            b.is_ascii_alphabetic() || matches!(b, b'_' | b'$') || (i > 0 && b.is_ascii_digit())
        })
}

fn filename(raw: &str) -> bool {
    (1..=256).contains(&raw.len())
        && !matches!(raw, "." | "..")
        && raw
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b"_@.-".contains(&b))
}

pub(super) struct Helpers<'s, 'a> {
    semantic: &'s Semantic<'a>,
    // Check all references once per declaration, even for many identical calls.
    eligible: HashSet<SymbolId>,
}

impl<'s, 'a> Helpers<'s, 'a> {
    pub(super) fn new(semantic: &'s Semantic<'a>, esm: bool) -> Self {
        let nodes = semantic.nodes();
        let scope = semantic.scoping();
        let mut eligible = HashSet::new();
        for node in nodes.iter() {
            if let AstKind::Function(f) = node.kind()
                && matches!(nodes.parent_kind(node.id()), AstKind::Program(_))
                && f.span.size() <= LIMIT
                && !f.r#async
                && !f.generator
                && f.params.items.is_empty()
                && f.params.rest.is_none()
                && let Some(id) = &f.id
                && let Some(sym) = id.symbol_id.get()
                && scope.symbol_declaration(sym) == node.id()
                && scope.symbol_redeclarations(sym).is_empty()
                && !scope.symbol_is_mutated(sym)
            {
                eligible.insert(sym);
            }
        }
        // In scripts, a block function can have a separate lexical symbol.
        // Veto even unrelated nested declarations rather than model Annex B.
        if !esm && !eligible.is_empty() {
            for node in nodes.iter() {
                if let AstKind::Function(f) = node.kind()
                    && f.is_function_declaration()
                    && !matches!(nodes.parent_kind(node.id()), AstKind::Program(_))
                    && let Some(id) = &f.id
                    && let Some(sym) = scope.get_binding(scope.root_scope_id(), id.name)
                {
                    eligible.remove(&sym);
                }
            }
        }
        Self { semantic, eligible }
    }

    pub(super) fn append(&self, out: &mut String, value: &Expression<'_>, src: &str) -> Option<()> {
        if let Expression::TemplateLiteral(t) = value {
            if t.span.size() > LIMIT {
                return None;
            }
            let [Expression::Identifier(dir)] = t.expressions.as_slice() else {
                return None;
            };
            let raw = t.span.source_text(src);
            let name = raw.strip_prefix("`${__dirname}/")?.strip_suffix('`')?;
            if !filename(name) {
                return None;
            }
            out.push_str(r#","preload_expression":{"kind":"dirname_template","dirname_span":"#);
            span(out, dir.span);
            out.push_str(r#","component_span":"#);
            span(out, Span::new(dir.span.end + 2, t.span.end - 1));
            out.push('}');
            return Some(());
        }
        let Expression::CallExpression(call) = value else {
            return None;
        };
        if call.span.size() > LIMIT || call.optional || !call.arguments.is_empty() {
            return None;
        }
        let Expression::Identifier(id) = &call.callee else {
            return None;
        };
        let scope = self.semantic.scoping();
        let sym = scope.get_reference(id.reference_id.get()?).symbol_id()?;
        if !self.eligible.contains(&sym) || !identifier(id.span.source_text(src)) {
            return None;
        }
        let AstKind::Function(f) = self.semantic.nodes().kind(scope.symbol_declaration(sym)) else {
            return None;
        };
        let binding = f.id.as_ref()?.span;
        let body = f.body.as_ref()?;
        if binding.source_text(src) != id.span.source_text(src) || !body.directives.is_empty() {
            return None;
        }
        let [Statement::ReturnStatement(ret)] = body.statements.as_slice() else {
            return None;
        };
        let Expression::CallExpression(join) = ret.argument.as_ref()? else {
            return None;
        };
        let Expression::StaticMemberExpression(method) = &join.callee else {
            return None;
        };
        if join.optional || method.optional || method.property.span.source_text(src) != "join" {
            return None;
        }
        let mut receiver = &method.object;
        while let Expression::StaticMemberExpression(m) = receiver {
            if m.optional || !identifier(m.property.span.source_text(src)) {
                return None;
            }
            receiver = &m.object;
        }
        let Expression::Identifier(root) = receiver else {
            return None;
        };
        let [Argument::Identifier(dir), Argument::StringLiteral(file)] = join.arguments.as_slice()
        else {
            return None;
        };
        let raw = file.span.source_text(src);
        if !identifier(root.span.source_text(src))
            || dir.span.source_text(src) != "__dirname"
            || !filename(&raw[1..raw.len() - 1])
        {
            return None;
        }
        out.push_str(r#","preload_expression":{"kind":"helper_join","dirname_span":"#);
        span(out, dir.span);
        out.push_str(r#","component_span":"#);
        span(out, Span::new(file.span.start + 1, file.span.end - 1));
        out.push_str(r#","callee_span":"#);
        span(out, id.span);
        out.push_str(r#","declaration_span":"#);
        span(out, f.span);
        out.push_str(r#","binding_span":"#);
        span(out, binding);
        out.push_str(r#","return_span":"#);
        span(out, ret.span);
        out.push_str(r#","join_span":"#);
        span(out, join.span);
        out.push('}');
        Some(())
    }
}
