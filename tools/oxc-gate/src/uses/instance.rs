// Lexical links only. Passing a window elsewhere leaves direct receiver
// syntax observable, but prevents any inference of exclusive ownership.
use super::rejection;
use oxc_ast::{
    AstKind,
    ast::{
        Argument, BindingIdentifier, BindingPattern, CallExpression, Expression,
        VariableDeclarationKind,
    },
};
use oxc_semantic::Semantic;
use oxc_span::{GetSpan, Span};
use std::fmt::Write;

#[derive(Clone, Copy)]
enum Use<'a> {
    Escape,
    Unresolved,
    Load(Span, Span),
    Attach(Span, Span, Span, Option<rejection::Rejection<'a>>),
}

#[derive(Clone, Copy)]
enum Origin {
    Window(Span),
    Contents { listener: Span, first: Span },
}

fn classify<'a>(
    semantic: &Semantic<'_>,
    origin: Origin,
    receiver: Span,
    mut parents: impl Iterator<Item = AstKind<'a>>,
    src: &str,
) -> Use<'a> {
    let first = parents.next();
    let Some(AstKind::StaticMemberExpression(m)) = first else {
        return match first {
            Some(AstKind::ComputedMemberExpression(m)) if m.object.span() == receiver => {
                Use::Unresolved
            }
            Some(AstKind::PrivateFieldExpression(_)) => Use::Unresolved,
            _ => Use::Escape,
        };
    };
    if m.optional || m.object.span() != receiver {
        return Use::Unresolved;
    }
    let (callee, attach) = match (origin, m.property.span.source_text(src)) {
        (Origin::Contents { .. }, "on") => (m.span, true),
        (Origin::Window(_), "loadURL") => (m.span, false),
        (Origin::Window(_), "webContents") => {
            let Some(AstKind::StaticMemberExpression(on)) = parents.next() else {
                return Use::Unresolved;
            };
            if on.optional
                || on.object.span() != m.span
                || on.property.span.source_text(src) != "on"
            {
                return Use::Unresolved;
            }
            (on.span, true)
        }
        _ => return Use::Unresolved,
    };
    let Some(AstKind::CallExpression(call)) = parents.next() else {
        return Use::Unresolved;
    };
    if call.optional || call.callee.span() != callee {
        return Use::Unresolved;
    }
    match (attach, call.arguments.as_slice()) {
        (false, [arg]) if !matches!(arg, Argument::SpreadElement(_)) => {
            Use::Load(call.span, arg.span())
        }
        (
            true,
            [
                Argument::StringLiteral(event),
                listener @ (Argument::ArrowFunctionExpression(_) | Argument::FunctionExpression(_)),
            ],
        ) if matches!(
            event.span.source_text(src),
            r#""will-attach-webview""# | "'will-attach-webview'"
        ) =>
        {
            Use::Attach(
                call.span,
                event.span,
                listener.span(),
                rejection::evidence(listener, semantic, src),
            )
        }
        _ => Use::Unresolved,
    }
}

pub(super) fn write_through<'a>(
    mut object: Span,
    parents: impl Iterator<Item = AstKind<'a>>,
) -> bool {
    for parent in parents {
        match parent {
            AstKind::StaticMemberExpression(m) if m.object.span() == object => object = m.span,
            AstKind::ComputedMemberExpression(m) if m.object.span() == object => object = m.span,
            AstKind::PrivateFieldExpression(m) if m.object.span() == object => object = m.span,
            AstKind::ChainExpression(e) => object = e.span,
            AstKind::ParenthesizedExpression(e) => object = e.span,
            AstKind::AssignmentExpression(a) => return a.left.span() == object,
            AstKind::AssignmentTargetWithDefault(t) => return t.binding.span() == object,
            AstKind::AssignmentTargetRest(_)
            | AstKind::UpdateExpression(_)
            | AstKind::ArrayAssignmentTarget(_) => return true,
            // A computed key reads the window. Only the binding is assigned.
            AstKind::AssignmentTargetPropertyProperty(t) => return t.binding.span() == object,
            AstKind::UnaryExpression(u) => return u.operator.is_delete(),
            AstKind::ForOfStatement(f) => return f.left.span() == object,
            AstKind::ForInStatement(f) => return f.left.span() == object,
            _ => return false,
        }
    }
    false
}

fn pos(s: Span) -> String {
    format!("[{},{}]", s.start, s.end)
}

pub(super) fn evidence<'a>(
    semantic: &Semantic<'a>,
    src: &str,
    ctor: Span,
    mut parents: impl Iterator<Item = AstKind<'a>>,
    budget: &mut usize,
) -> Result<Option<String>, &'static str> {
    let (
        Some(AstKind::NewExpression(new)),
        Some(AstKind::VariableDeclarator(d)),
        Some(AstKind::VariableDeclaration(decl)),
    ) = (parents.next(), parents.next(), parents.next())
    else {
        return Ok(None);
    };
    let BindingPattern::BindingIdentifier(b) = &d.id else {
        return Ok(None);
    };
    if new.span != ctor
        || !matches!(&d.init,Some(Expression::NewExpression(e)) if e.span==ctor)
        || !matches!(
            decl.kind,
            VariableDeclarationKind::Const | VariableDeclarationKind::Let
        )
        || decl.declarations.len() != 1
        || b.span.source_text(src) != b.name.as_str()
        || d.span.start != b.span.start
        || d.span.end != ctor.end
    {
        return Ok(None);
    }
    references(semantic, src, b, Origin::Window(d.span), budget)
}

// The enclosing row retains the status of the app binding. A callback link
// only describes references to its parameter, even on an escaped app row.
pub(super) fn contents(
    semantic: &Semantic<'_>,
    src: &str,
    call: &CallExpression<'_>,
    budget: &mut usize,
) -> Result<Option<String>, &'static str> {
    let [Argument::StringLiteral(event), listener] = call.arguments.as_slice() else {
        return Ok(None);
    };
    if call.optional
        || !matches!(
            event.span.source_text(src),
            "'web-contents-created'" | r#""web-contents-created""#
        )
    {
        return Ok(None);
    }
    let params = match listener {
        Argument::ArrowFunctionExpression(f) => &f.params,
        Argument::FunctionExpression(f) => &f.params,
        _ => return Ok(None),
    };
    let Some(param) = params.items.get(1) else {
        return Ok(None);
    };
    let BindingPattern::BindingIdentifier(b) = &param.pattern else {
        return Ok(None);
    };
    if param.initializer.is_some()
        || param.span != b.span
        || b.span.source_text(src) != b.name.as_str()
    {
        return Ok(None);
    }
    references(
        semantic,
        src,
        b,
        Origin::Contents {
            listener: listener.span(),
            first: params.items[0].span,
        },
        budget,
    )
}

fn references(
    semantic: &Semantic<'_>,
    src: &str,
    b: &BindingIdentifier<'_>,
    origin: Origin,
    budget: &mut usize,
) -> Result<Option<String>, &'static str> {
    let sym = b.symbol_id.get().ok_or("unread")?;
    let nodes = semantic.nodes();
    let mut refs = Vec::new();
    let mut hazard = !semantic.scoping().symbol_redeclarations(sym).is_empty();
    let boundary = match origin {
        Origin::Window(d) => d.end,
        Origin::Contents { .. } => b.span.end,
    };
    for r in semantic.symbol_references(sym) {
        *budget = budget.checked_sub(1).ok_or("resource")?;
        let AstKind::IdentifierReference(id) = nodes.kind(r.node_id()) else {
            return Err("unread");
        };
        if let Origin::Contents { listener, .. } = origin
            && (id.span.start < listener.start || id.span.end > listener.end)
        {
            return Ok(None);
        }
        let ancestors = nodes.ancestors(r.node_id()).map(|n| n.kind());
        let write = r.is_write() || write_through(id.span, ancestors.clone());
        hazard |= write;
        let kind =
            if write || id.span.start < boundary || id.span.source_text(src) != b.name.as_str() {
                Use::Unresolved
            } else {
                classify(semantic, origin, id.span, ancestors, src)
            };
        refs.push((id.span, kind));
    }
    refs.sort_by_key(|(s, _)| s.start);
    let mut out = String::from("{");
    match origin {
        Origin::Window(d) => write!(out, r#""declaration_span":{},"#, pos(d)),
        Origin::Contents { first, .. } => write!(out, r#""first_parameter_span":{},"#, pos(first)),
    }
    .unwrap();
    write!(out, r#""binding_span":{},"references":["#, pos(b.span)).unwrap();
    for (i, (span, kind)) in refs.into_iter().enumerate() {
        if i != 0 {
            out.push(',');
        }
        let (name, call, args) = match kind {
            Use::Load(c, a) if !hazard => ("loadURL", pos(c), pos(a)),
            Use::Attach(c, a, b, _) if !hazard => (
                "will-attach-webview",
                pos(c),
                format!("{},{}", pos(a), pos(b)),
            ),
            Use::Escape => ("escape", "null".into(), String::new()),
            _ => ("unresolved", "null".into(), String::new()),
        };
        write!(
            out,
            r#"{{"receiver_span":{},"kind":"{name}","call_span":{call},"arguments":[{args}]"#,
            pos(span)
        )
        .unwrap();
        if !hazard && let Use::Attach(_, _, _, Some(evidence)) = kind {
            evidence.append(&mut out, semantic, src, budget)?;
        }
        out.push('}');
    }
    out.push_str("]}");
    Ok(Some(out))
}
