// Source-order observations only. Neither Object.assign nor the final
// argument or any intervening reference establishes a resulting value.
use super::{options, preload::Helpers};
use oxc_ast::{
    AstKind,
    ast::{Argument, BindingPattern, Expression, NewExpression, VariableDeclarationKind},
};
use oxc_semantic::{NodeId, Semantic, SymbolId};
use oxc_span::{GetSpan, Span};
use std::collections::HashMap;
use std::fmt::Write;

fn plain(s: Span, src: &str) -> bool {
    let raw = s.source_text(src);
    (1..=256).contains(&raw.len())
        && raw.bytes().enumerate().all(|(i, b)| {
            b.is_ascii_alphabetic() || matches!(b, b'_' | b'$') || (i > 0 && b.is_ascii_digit())
        })
}

fn pos(s: Span) -> String {
    format!("[{},{}]", s.start, s.end)
}

struct Initial {
    decl: Span,
    binding: Span,
    call: Span,
    callee: Span,
    source: Span,
    initial: String,
    refs: Vec<(Span, NodeId)>,
}

#[derive(Default)]
pub(super) struct Cache(HashMap<SymbolId, Option<Initial>>);

fn collect(
    semantic: &Semantic<'_>,
    src: &str,
    sym: SymbolId,
    helpers: &Helpers<'_, '_>,
) -> Result<Option<Initial>, &'static str> {
    let scope = semantic.scoping();
    let nodes = semantic.nodes();
    let node = scope.symbol_declaration(sym);
    let AstKind::VariableDeclarator(d) = nodes.kind(node) else {
        return Ok(None);
    };
    let AstKind::VariableDeclaration(decl) = nodes.parent_kind(node) else {
        return Ok(None);
    };
    let (BindingPattern::BindingIdentifier(b), Some(Expression::CallExpression(call))) =
        (&d.id, &d.init)
    else {
        return Ok(None);
    };
    let Expression::StaticMemberExpression(m) = &call.callee else {
        return Ok(None);
    };
    let Expression::Identifier(object) = &m.object else {
        return Ok(None);
    };
    let [Argument::ObjectExpression(obj), Argument::Identifier(last)] = call.arguments.as_slice()
    else {
        return Ok(None);
    };
    if !matches!(
        nodes.parent_kind(nodes.parent_id(node)),
        AstKind::Program(_) | AstKind::BlockStatement(_) | AstKind::FunctionBody(_)
    ) || !matches!(
        decl.kind,
        VariableDeclarationKind::Const | VariableDeclarationKind::Let
    ) || decl.declarations.len() != 1
        || !scope.symbol_redeclarations(sym).is_empty()
        || b.symbol_id.get() != Some(sym)
        || !plain(b.span, src)
        || !plain(last.span, src)
        || d.span.start != b.span.start
        || d.span.end != call.span.end
        || call.optional
        || m.optional
        || m.property.span.source_text(src) != "assign"
        || object.span.source_text(src) != "Object"
        || object
            .reference_id
            .get()
            .is_none_or(|rid| scope.get_reference(rid).symbol_id().is_some())
    {
        return Ok(None);
    }
    let mut refs = Vec::new();
    for r in semantic.symbol_references(sym) {
        if r.is_write() {
            return Ok(None);
        }
        let AstKind::IdentifierReference(id) = nodes.kind(r.node_id()) else {
            return Ok(None);
        };
        if id.span.start < d.span.end {
            return Ok(None);
        }
        refs.push((id.span, r.node_id()));
    }
    refs.sort_unstable_by_key(|(span, _)| span.start);
    Ok(Some(Initial {
        decl: d.span,
        binding: b.span,
        call: call.span,
        callee: m.span,
        source: last.span,
        initial: options::evidence(obj, src, helpers)?,
        refs,
    }))
}

fn classify(
    semantic: &Semantic<'_>,
    src: &str,
    id: Span,
    node: NodeId,
) -> Option<(&'static str, Span, Span)> {
    let nodes = semantic.nodes();
    let AstKind::StaticMemberExpression(m) = nodes.parent_kind(node) else {
        return None;
    };
    if m.object.span() != id || m.optional || !plain(id, src) || !plain(m.property.span, src) {
        return None;
    }
    let parent = nodes.parent_kind(nodes.parent_id(node));
    match parent {
        AstKind::AssignmentExpression(a) if a.left.span() == m.span => {
            if !a.operator.is_assign() {
                return None;
            }
            return Some(("assign", m.property.span, a.span));
        }
        AstKind::AssignmentExpression(a) if a.right.span() == m.span => (),
        AstKind::VariableDeclarator(d) if d.init.as_ref().is_some_and(|e| e.span() == m.span) => (),
        AstKind::UnaryExpression(u) if !u.operator.is_delete() => (),
        AstKind::CallExpression(c) if c.callee.span() != m.span => (),
        AstKind::ObjectProperty(p) if p.value.span() == m.span => (),
        AstKind::ForOfStatement(f) if f.right.span() == m.span => (),
        AstKind::ForInStatement(f) if f.right.span() == m.span => (),
        AstKind::NewExpression(c) if c.callee.span() != m.span => (),
        AstKind::BinaryExpression(_)
        | AstKind::ArrayExpression(_)
        | AstKind::TemplateLiteral(_)
        | AstKind::AwaitExpression(_)
        | AstKind::YieldExpression(_)
        | AstKind::SequenceExpression(_)
        | AstKind::SpreadElement(_)
        | AstKind::WhileStatement(_)
        | AstKind::DoWhileStatement(_)
        | AstKind::ForStatement(_)
        | AstKind::SwitchStatement(_)
        | AstKind::SwitchCase(_)
        | AstKind::ThrowStatement(_)
        | AstKind::LogicalExpression(_)
        | AstKind::ExpressionStatement(_)
        | AstKind::ConditionalExpression(_)
        | AstKind::IfStatement(_)
        | AstKind::ReturnStatement(_) => (),
        _ => return None,
    }
    Some(("read", m.property.span, m.span))
}

impl Cache {
    pub(super) fn evidence(
        &mut self,
        semantic: &Semantic<'_>,
        src: &str,
        new: &NewExpression<'_>,
        helpers: &Helpers<'_, '_>,
        budget: &mut usize,
    ) -> Result<Option<String>, &'static str> {
        let [Argument::Identifier(arg)] = new.arguments.as_slice() else {
            return Ok(None);
        };
        if !plain(arg.span, src) {
            return Ok(None);
        }
        let Some(sym) = arg
            .reference_id
            .get()
            .and_then(|rid| semantic.scoping().get_reference(rid).symbol_id())
        else {
            return Ok(None);
        };
        // Cache refusals as well. For a repeated use, only the prefix that
        // will be charged to this row is visited again.
        let item = match self.0.entry(sym) {
            std::collections::hash_map::Entry::Vacant(e) => {
                e.insert(collect(semantic, src, sym, helpers)?)
            }
            std::collections::hash_map::Entry::Occupied(e) => e.into_mut(),
        };
        let Some(item) = item else { return Ok(None) };
        if item.decl.end > new.span.start {
            return Ok(None);
        }
        let count = item.refs.partition_point(|(s, _)| s.start < arg.span.start);
        *budget = budget.checked_sub(count).ok_or("resource")?;
        let mut out = format!(
            r#"{{"declaration_span":{},"binding_span":{},"argument_span":{},"call_span":{},"callee_span":{},"initial":{},"source_span":{},"references":["#,
            pos(item.decl),
            pos(item.binding),
            pos(arg.span),
            pos(item.call),
            pos(item.callee),
            item.initial,
            pos(item.source)
        );
        for (i, &(id, node)) in item.refs[..count].iter().enumerate() {
            if i != 0 {
                out.push(',');
            }
            // An assignment may enclose this constructor in its RHS.
            // Only the identifier is then wholly inside the interval.
            if let Some((kind, key, span)) = classify(semantic, src, id, node)
                && span.end <= new.span.start
            {
                write!(
                    out,
                    r#"{{"kind":"{kind}","receiver_span":{},"key":"{}","key_span":{},"span":{}}}"#,
                    pos(id),
                    key.source_text(src),
                    pos(key),
                    pos(span)
                )
                .unwrap();
            } else {
                write!(
                    out,
                    r#"{{"kind":"other","receiver_span":{},"key":null,"key_span":null,"span":{}}}"#,
                    pos(id),
                    pos(id)
                )
                .unwrap();
            }
        }
        out.push_str("]}");
        Ok(Some(out))
    }
}
