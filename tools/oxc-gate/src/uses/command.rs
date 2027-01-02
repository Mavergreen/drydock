// Extra syntax on the existing ns.app.commandLine row. Never split a flag,
// coerce a value, or assume a spread occupies exactly one argument slot.
use super::options::quoted;
use oxc_ast::ast::{Argument, CallExpression};
use oxc_span::{GetSpan, Span};
use std::fmt::Write;
pub(super) const ARG_LIMIT: usize = 64;
const TEXT_LIMIT: usize = 256;

fn pos(s: Span) -> String {
    format!("[{},{}]", s.start, s.end)
}
fn literal(a: &Argument<'_>, src: &str) -> Option<String> {
    let Argument::StringLiteral(s) = a else {
        return None;
    };
    let raw = s.span.source_text(src);
    if raw.len() > TEXT_LIMIT + 2 || raw.contains('\\') {
        return None;
    }
    let mut json = String::new();
    quoted(&mut json, &raw[1..raw.len() - 1]);
    Some(json)
}

pub fn evidence(
    call: &CallExpression<'_>,
    receiver: Span,
    app: Span,
    line: Span,
    method: Span,
    src: &str,
) -> String {
    let name = method.source_text(src);
    let mut args = String::new();
    let missing = r#"{"kind":"missing","span":null,"text":null}"#;
    let unknown = r#"{"kind":"unknown","span":null,"text":null}"#;
    let mut slots = [missing.to_string(), missing.to_string()];
    let mut uncertain = false;
    for (i, a) in call.arguments.iter().take(ARG_LIMIT).enumerate() {
        let spread = matches!(a, Argument::SpreadElement(_));
        let text = literal(a, src);
        let kind = if text.is_some() { "literal" } else { "unknown" };
        let token = text.as_deref().unwrap_or("null");
        let span = pos(a.span());
        if i > 0 {
            args.push(',');
        }
        write!(
            args,
            r#"{{"span":{span},"spread":{spread},"kind":"{kind}","text":{token}}}"#
        )
        .unwrap();
        if spread && i < 2 {
            uncertain = true;
            slots[i..].fill(unknown.to_string());
        } else if i < 2 && !uncertain {
            slots[i] = format!(r#"{{"kind":"{kind}","text":{token},"span":{span}}}"#);
        }
    }
    let (key, val, arg) = if name == "appendSwitch" {
        (slots[0].as_str(), slots[1].as_str(), "null")
    } else {
        ("null", "null", slots[0].as_str())
    };
    format!(
        r#"{{"method":"{name}","span":{},"callee_span":{},"receiver_span":{},"app_span":{},"command_line_span":{},"method_span":{},"arguments":[{args}],"truncated":{},"name":{key},"value":{val},"argument":{arg}}}"#,
        pos(call.span),
        pos(call.callee.span()),
        pos(receiver),
        pos(app),
        pos(line),
        pos(method),
        call.arguments.len() > ARG_LIMIT
    )
}
