// A terminal run of statements, in source order. Neither the preceding
// conditions nor the values of dynamic expressions are evaluated.
use super::options::span;
use oxc_ast::{
    AstKind,
    ast::{
        AssignmentTarget, BindingPattern, Expression, FormalParameters, FunctionBody, Statement,
    },
};
use oxc_semantic::Semantic;
use oxc_span::{GetSpan, Span};
use oxc_syntax::symbol::SymbolId;
use std::fmt::Write;

struct Item {
    preferences: bool,
    statement: Span,
    receiver: Span,
    key: Span,
    value: Option<(Span, bool)>,
}

fn item(
    stmt: &Statement<'_>,
    semantic: &Semantic<'_>,
    src: &str,
    prefs: SymbolId,
    params: SymbolId,
) -> Option<Item> {
    let Statement::ExpressionStatement(expr) = stmt else {
        return None;
    };
    let (member, value) = match &expr.expression {
        Expression::AssignmentExpression(a) if a.operator.is_assign() => {
            let AssignmentTarget::StaticMemberExpression(m) = &a.left else {
                return None;
            };
            (
                m,
                Some((
                    a.right.span(),
                    matches!(a.right, Expression::BooleanLiteral(_)),
                )),
            )
        }
        Expression::UnaryExpression(u) if u.operator.is_delete() => {
            let Expression::StaticMemberExpression(m) = &u.argument else {
                return None;
            };
            (m, None)
        }
        _ => return None,
    };
    let Expression::Identifier(id) = &member.object else {
        return None;
    };
    if member.optional
        || id.span.source_text(src) != id.name.as_str()
        || member.property.span.source_text(src) != member.property.name.as_str()
    {
        return None;
    }
    let sym = semantic
        .scoping()
        .get_reference(id.reference_id.get()?)
        .symbol_id()?;
    if sym != prefs && sym != params {
        return None;
    }
    Some(Item {
        preferences: sym == prefs,
        statement: stmt.span(),
        receiver: id.span,
        key: member.property.span,
        value,
    })
}

// Only simple params.key reads in the guard or the intervening if. Bound
// the ancestry walk even for many reads inside a deeply nested expression.
fn read<'a>(
    id: Span,
    mut parents: impl Iterator<Item = AstKind<'a>>,
    region: Span,
    src: &str,
) -> bool {
    let Some(AstKind::StaticMemberExpression(m)) = parents.next() else {
        return false;
    };
    if m.object.span() != id
        || m.optional
        || m.property.span.source_text(src) != m.property.name.as_str()
    {
        return false;
    }
    let mut child = m.span;
    for parent in parents.take(32) {
        if child == region {
            return true;
        }
        match parent {
            AstKind::ObjectProperty(p) if p.value.span() == child => (),
            AstKind::CallExpression(c) if c.callee.span() != child => (),
            AstKind::UnaryExpression(u) if !u.operator.is_delete() => (),
            AstKind::ObjectExpression(_)
            | AstKind::IfStatement(_)
            | AstKind::BlockStatement(_)
            | AstKind::ExpressionStatement(_)
            | AstKind::ParenthesizedExpression(_)
            | AstKind::ConditionalExpression(_)
            | AstKind::LogicalExpression(_)
            | AstKind::BinaryExpression(_) => (),
            _ => return false,
        }
        child = parent.span();
    }
    false
}

struct Run {
    prefs: Span,
    params: Span,
    intervening: Option<Span>,
    items: Vec<Item>,
}

fn extract(
    parameters: &FormalParameters<'_>,
    body: &FunctionBody<'_>,
    semantic: &Semantic<'_>,
    src: &str,
    budget: usize,
) -> Option<Result<Run, &'static str>> {
    let [_, p, q] = parameters.items.as_slice() else {
        return None;
    };
    let (BindingPattern::BindingIdentifier(p), BindingPattern::BindingIdentifier(q)) =
        (&p.pattern, &q.pattern)
    else {
        return None;
    };
    let (prefs, params) = (p.symbol_id.get()?, q.symbol_id.get()?);
    let scope = semantic.scoping();
    // A function can hand off its parameters via arguments[i] without a
    // reference to either symbol. Include nested captures conservatively.
    // Avoid scanning an unbounded file-wide list per listener.
    // Sloppy functions may also redeclare arguments with var.
    if scope
        .get_binding(scope.symbol_scope_id(prefs), "arguments".into())
        .is_some()
    {
        return None;
    }
    if let Some(ids) = scope.root_unresolved_references().get("arguments")
        && (ids.len() > super::MAX_USES
            || ids.iter().any(|&rid| {
                let node = semantic.nodes().kind(scope.get_reference(rid).node_id());
                body.span.contains_inclusive(node.span())
            }))
    {
        return None;
    }
    if prefs == params
        || [prefs, params]
            .iter()
            .any(|s| !scope.symbol_redeclarations(*s).is_empty())
    {
        return None;
    }
    let [Statement::IfStatement(guard), tail @ ..] = body.statements.as_slice() else {
        return None;
    };
    let (intervening, tail) = match tail {
        [Statement::IfStatement(other), rest @ ..] => (Some(other.span), rest),
        _ => (None, tail),
    };
    let start = tail.first()?.span().start;
    let mut items = Vec::new();
    let mut n_prefs = 0;
    for stmt in tail {
        let op = item(stmt, semantic, src, prefs, params)?;
        n_prefs += usize::from(op.preferences);
        if items.len() < budget {
            items.push(op);
        }
    }
    // Every operation has one distinct receiver. Any other preference use
    // (including an RHS, handoff or closure) prevents this description.
    if scope.get_resolved_reference_ids(prefs).len() != n_prefs {
        return None;
    }
    let mut n_params = tail.len() - n_prefs;
    let nodes = semantic.nodes();
    for r in semantic.symbol_references(params) {
        let AstKind::IdentifierReference(id) = nodes.kind(r.node_id()) else {
            return None;
        };
        if id.span.start >= start {
            continue;
        }
        let region = [Some(guard.test.span()), intervening]
            .into_iter()
            .flatten()
            .find(|s| s.contains_inclusive(id.span))?;
        if r.is_write()
            || id.span.source_text(src) != q.name.as_str()
            || !read(
                id.span,
                nodes.ancestors(r.node_id()).map(|n| n.kind()),
                region,
                src,
            )
        {
            return None;
        }
        n_params += 1;
    }
    if n_params != scope.get_resolved_reference_ids(params).len() {
        return None;
    }
    if tail.len() > budget {
        return Some(Err("resource"));
    }
    Some(Ok(Run {
        prefs: p.span,
        params: q.span,
        intervening,
        items,
    }))
}

pub(super) fn append(
    parameters: &FormalParameters<'_>,
    body: &FunctionBody<'_>,
    semantic: &Semantic<'_>,
    src: &str,
    budget: &mut usize,
    out: &mut String,
) -> Result<(), &'static str> {
    let Some(run) = extract(parameters, body, semantic, src, *budget).transpose()? else {
        return Ok(());
    };
    *budget -= run.items.len();
    out.push_str(r#","guest_writes":{"preferences_binding_span":"#);
    span(out, run.prefs);
    out.push_str(r#","params_binding_span":"#);
    span(out, run.params);
    out.push_str(r#","intervening_span":"#);
    if let Some(s) = run.intervening {
        span(out, s);
    } else {
        out.push_str("null");
    }
    out.push_str(r#","items":["#);
    for (i, op) in run.items.into_iter().enumerate() {
        if i != 0 {
            out.push(',');
        }
        let target = if op.preferences {
            "preferences"
        } else {
            "params"
        };
        let action = if op.value.is_some() {
            "assign"
        } else {
            "delete"
        };
        write!(out, r#"{{"target":"{target}","op":"{action}","span":"#).unwrap();
        span(out, op.statement);
        out.push_str(r#","receiver_span":"#);
        span(out, op.receiver);
        out.push_str(r#","key_span":"#);
        span(out, op.key);
        if let Some((v, boolean)) = op.value {
            let kind = if boolean { "boolean" } else { "dynamic" };
            write!(out, r#","value_kind":"{kind}","value_span":"#).unwrap();
            span(out, v);
        } else {
            out.push_str(r#","value_kind":null,"value_span":null"#);
        }
        out.push('}');
    }
    out.push_str("]}");
    Ok(())
}
