// Two listener body shapes only. The condition and any following statements
// are opaque; these spans do not describe the result of running the hook.
use oxc_ast::ast::{
    Argument, ArrowFunctionBody, BindingPattern, Expression, FormalParameters, FunctionBody,
    Statement,
};
use oxc_semantic::Semantic;
use oxc_span::{GetSpan, Span};
use std::collections::HashSet;
use std::fmt::Write;

#[derive(Clone, Copy)]
pub(super) struct Rejection<'a> {
    params: &'a FormalParameters<'a>,
    binding: Span,
    receiver: Span,
    call: Span,
    branch: Option<(Span, Span)>,
    body: &'a FunctionBody<'a>,
}

pub(super) fn evidence<'a>(
    listener: &'a Argument<'a>,
    semantic: &Semantic<'_>,
    src: &str,
) -> Option<Rejection<'a>> {
    let (params, body, name) = match listener {
        Argument::ArrowFunctionExpression(f) if !f.r#async => {
            let ArrowFunctionBody::FunctionBody(body) = &f.body else {
                return None;
            };
            (&f.params, body.as_ref(), None)
        }
        Argument::FunctionExpression(f) if !f.r#async && !f.generator => {
            (&f.params, f.body.as_deref()?, f.id.as_ref())
        }
        _ => return None,
    };
    if !body.directives.is_empty() || params.rest.is_some() {
        return None;
    }
    let (stmt, branch) = match body.statements.as_slice() {
        [Statement::IfStatement(test), ..] if test.alternate.is_none() => {
            let Statement::BlockStatement(block) = &test.consequent else {
                return None;
            };
            let [stmt, Statement::ReturnStatement(ret)] = block.body.as_slice() else {
                return None;
            };
            if ret.argument.is_some() {
                return None;
            }
            (stmt, Some((test.test.span(), ret.span)))
        }
        [stmt] => (stmt, None),
        _ => return None,
    };
    let Statement::ExpressionStatement(expr) = stmt else {
        return None;
    };
    let Expression::CallExpression(call) = &expr.expression else {
        return None;
    };
    let Expression::StaticMemberExpression(member) = &call.callee else {
        return None;
    };
    let Expression::Identifier(receiver) = &member.object else {
        return None;
    };
    if call.optional
        || member.optional
        || !call.arguments.is_empty()
        || member.property.span.source_text(src) != "preventDefault"
    {
        return None;
    }

    let BindingPattern::BindingIdentifier(event) = &params.items.first()?.pattern else {
        return None;
    };
    if name.is_some_and(|n| n.name == event.name || n.span.source_text(src) != n.name.as_str()) {
        return None;
    }
    let mut seen = HashSet::new();
    for param in &params.items {
        let BindingPattern::BindingIdentifier(id) = &param.pattern else {
            return None;
        };
        if param.initializer.is_some()
            || param.span != id.span
            || id.span.source_text(src) != id.name.as_str()
            || !seen.insert(id.name.as_str())
        {
            return None;
        }
    }
    let scope = semantic.scoping();
    let sym = event.symbol_id.get()?;
    let rid = receiver.reference_id.get()?;
    let reference = scope.get_reference(rid);
    // A second use, even in the opaque suffix or a nested closure, can
    // pass the event elsewhere or change its method. Keep the attach only.
    if receiver.span.source_text(src) != event.name.as_str()
        || reference.symbol_id() != Some(sym)
        || reference.is_write()
        || !scope.symbol_redeclarations(sym).is_empty()
        || scope.get_resolved_reference_ids(sym) != [rid]
    {
        return None;
    }
    Some(Rejection {
        binding: event.span,
        receiver: receiver.span,
        call: call.span,
        branch,
        body,
        params,
    })
}

impl Rejection<'_> {
    pub(super) fn append(
        self,
        out: &mut String,
        semantic: &Semantic<'_>,
        src: &str,
        budget: &mut usize,
    ) -> Result<(), &'static str> {
        let pos = |s: Span| format!("[{},{}]", s.start, s.end);
        let (condition, ret) = match self.branch {
            Some((test, ret)) => (pos(test), pos(ret)),
            None => ("null".into(), "null".into()),
        };
        write!(out,r#","rejection":{{"binding_span":{},"receiver_span":{},"call_span":{},"condition_span":{},"return_span":{},"body_span":{}}}"#,pos(self.binding),pos(self.receiver),pos(self.call),condition,ret,pos(self.body.span)).unwrap();
        if self.branch.is_some() {
            super::guest::append(self.params, self.body, semantic, src, budget, out)?;
        }
        Ok(())
    }
}
