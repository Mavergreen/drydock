// Syntax evidence only. Keep source order and all duplicates within a shared
// per-constructor budget. Never combine writes or interpret preference values.
use oxc_ast::ast::{
    Expression, ObjectExpression, ObjectMethodKind, ObjectPropertyKind, PropertyKey,
};
use oxc_span::{GetSpan, Span};
use std::fmt::Write;

const MAX_PROPERTIES: usize = 256;

pub fn evidence(
    obj: &ObjectExpression<'_>,
    source: &str,
    helpers: &super::preload::Helpers<'_, '_>,
) -> Result<String, &'static str> {
    let mut out = String::new();
    let mut remaining = MAX_PROPERTIES;
    if object(&mut out, obj, source, true, &mut remaining, helpers) {
        return Err("resource");
    }
    Ok(out)
}

pub(crate) fn span(out: &mut String, s: Span) {
    write!(out, "[{},{}]", s.start, s.end).unwrap();
}

// A raw spelling is always available from key_span. Never guess computed,
// numeric or escaped names. Strip only the quotes of plain strings.
pub(crate) fn key_name<'s>(key: &PropertyKey<'_>, source: &'s str) -> Option<&'s str> {
    let raw = key.span().source_text(source);
    if raw.contains('\\') {
        return None;
    }
    match key {
        PropertyKey::StaticIdentifier(_) => Some(raw),
        PropertyKey::StaticStringLiteral(_) => raw.get(1..raw.len() - 1),
        _ => None,
    }
}

pub(crate) fn quoted(out: &mut String, text: &str) {
    out.push('"');
    for c in text.chars() {
        match c {
            '"' | '\\' | '\0'..='\u{1f}' => write!(out, "\\u{:04x}", c as u32).unwrap(),
            _ => out.push(c),
        }
    }
    out.push('"');
}

fn value_kind(value: &Expression<'_>) -> &'static str {
    match value {
        Expression::BooleanLiteral(_) => "boolean",
        Expression::StringLiteral(_) => "string",
        Expression::NumericLiteral(_) => "number",
        Expression::NullLiteral(_) => "null",
        Expression::ArrayExpression(_) => "array",
        Expression::ObjectExpression(_) => "object",
        _ => "dynamic",
    }
}

fn object(
    out: &mut String,
    obj: &ObjectExpression<'_>,
    source: &str,
    outer: bool,
    remaining: &mut usize,
    helpers: &super::preload::Helpers<'_, '_>,
) -> bool {
    out.push_str(r#"{"span":"#);
    span(out, obj.span);
    out.push_str(r#","properties":["#);
    let mut truncated = false;
    for (index, prop) in obj.properties.iter().enumerate() {
        if *remaining == 0 {
            truncated = true;
            break;
        }
        *remaining -= 1;
        if index > 0 {
            out.push(',');
        }
        let (kind, key, value, syntax) = match prop {
            ObjectPropertyKind::SpreadProperty(p) => {
                ("spread", None, Some(p.argument.span()), "opaque")
            }
            ObjectPropertyKind::MethodProperty(p) => {
                let kind = match p.kind {
                    ObjectMethodKind::Method => "method",
                    ObjectMethodKind::Get => "get",
                    ObjectMethodKind::Set => "set",
                };
                (kind, Some(&p.key), None, "opaque")
            }
            ObjectPropertyKind::ObjectProperty(p) => {
                let kind = if p.shorthand {
                    "shorthand"
                } else if !p.key.is_computed() && p.key.span().source_text(source).contains('\\') {
                    "escaped_key"
                } else if key_name(&p.key, source) == Some("__proto__") {
                    "prototype"
                } else {
                    "data"
                };
                (
                    kind,
                    Some(&p.key),
                    Some(p.value.span()),
                    value_kind(&p.value),
                )
            }
        };
        let name = key.and_then(|k| key_name(k, source));
        out.push_str(r#"{"span":"#);
        span(out, prop.span());
        write!(
            out,
            r#","kind":"{kind}","computed":{},"key":"#,
            key.is_some_and(|k| k.is_computed())
        )
        .unwrap();
        if let Some(name) = name {
            quoted(out, name);
        } else {
            out.push_str("null");
        }
        out.push_str(r#","key_span":"#);
        if let Some(key) = key {
            span(out, key.span());
        } else {
            out.push_str("null");
        }
        write!(out, r#","value_kind":"{syntax}","value_span":"#).unwrap();
        if let Some(value) = value {
            span(out, value);
        } else {
            out.push_str("null");
        }
        out.push_str(r#","web_preferences":"#);
        if outer
            && kind == "data"
            && name == Some("webPreferences")
            && let ObjectPropertyKind::ObjectProperty(p) = prop
            && let Expression::ObjectExpression(nested) = &p.value
        {
            truncated |= object(out, nested, source, false, remaining, helpers);
        } else {
            out.push_str("null");
        }
        if !outer
            && kind == "data"
            && name == Some("preload")
            && let ObjectPropertyKind::ObjectProperty(p) = prop
        {
            helpers.append(out, &p.value, source);
        }
        out.push('}');
    }
    write!(out, r#"],"truncated":{truncated}}}"#).unwrap();
    truncated
}
