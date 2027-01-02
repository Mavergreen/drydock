use super::options::{key_name, quoted, span};
use oxc_ast::ast::{
    Argument, ArrayExpressionElement, Expression, ObjectExpression, ObjectPropertyKind,
};
use oxc_semantic::Scoping;
use oxc_span::{GetSpan, Span};
use oxc_syntax::symbol::SymbolId;
use std::{
    collections::{BTreeSet, HashMap},
    fmt::Write,
};

pub type Constants = HashMap<SymbolId, (Span, Span, Span)>;
fn range(s: Option<Span>) -> String {
    let mut v = String::new();
    if let Some(s) = s {
        span(&mut v, s)
    } else {
        v.push_str("null")
    }
    v
}
fn string(s: &str) -> String {
    let mut v = String::new();
    quoted(&mut v, s);
    v
}
pub struct Evidence<'a> {
    pub source: &'a str,
    pub constants: &'a Constants,
    pub scope: &'a Scoping,
}
impl Evidence<'_> {
    fn scheme(&self, e: &Expression<'_>) -> Option<String> {
        let (origin, decl, bind, lit) = match e {
            Expression::StringLiteral(s) => ("literal", None, None, s.span),
            Expression::Identifier(i) if !i.span.source_text(self.source).contains('\\') => {
                let sym = self
                    .scope
                    .get_reference(i.reference_id.get()?)
                    .symbol_id()?;
                let &(d, b, l) = self.constants.get(&sym)?;
                if d.end > i.span.start || b.source_text(self.source).contains('\\') {
                    return None;
                }
                ("const", Some(d), Some(b), l)
            }
            _ => return None,
        };
        let raw = lit.source_text(self.source);
        if raw.len() > 258 || raw.contains('\\') {
            return None;
        }
        Some(format!(
            r#"{{"name":{},"origin":"{}","span":{},"declaration_span":{},"binding_span":{},"literal_span":{}}}"#,
            string(&raw[1..raw.len() - 1]),
            origin,
            range(Some(e.span())),
            range(decl),
            range(bind),
            range(Some(lit))
        ))
    }

    fn object(
        &self,
        obj: &ObjectExpression<'_>,
        flags: bool,
        budget: &mut usize,
        truncated: &mut bool,
    ) -> (String, bool) {
        let mut props = String::new();
        let mut seen = BTreeSet::new();
        let mut enabled = BTreeSet::new();
        let mut scheme = None;
        let mut privileges = None;
        let mut ambiguous = false;
        let mut bad = false;
        for (idx, p) in obj.properties.iter().enumerate() {
            if *budget == 0 {
                *truncated = true;
                ambiguous = true;
                break;
            }
            *budget -= 1;
            if idx > 0 {
                props.push(',');
            }
            let (kind, key, val) = match p {
                ObjectPropertyKind::SpreadProperty(p) => ("spread", None, Some(&p.argument)),
                ObjectPropertyKind::MethodProperty(p) => ("method", Some(&p.key), None),
                ObjectPropertyKind::ObjectProperty(p) => (
                    if p.shorthand {
                        "shorthand"
                    } else if p.key.is_computed() {
                        "computed"
                    } else {
                        "data"
                    },
                    Some(&p.key),
                    Some(&p.value),
                ),
            };
            let name = key
                .and_then(|k| key_name(k, self.source))
                .filter(|n| n.len() <= 256);
            let boolean = match val {
                Some(Expression::BooleanLiteral(b)) if kind == "data" => Some(b.value),
                _ => None,
            };
            write!(
                props,
                r#"{{"span":{},"kind":"{}","key":{},"key_span":{},"value_span":{},"boolean":{}}}"#,
                range(Some(p.span())),
                kind,
                name.map_or("null".into(), string),
                range(key.map(GetSpan::span)),
                range(val.map(GetSpan::span)),
                boolean.map_or("null".into(), |b| b.to_string())
            )
            .unwrap();
            let Some(k) = name else {
                ambiguous = true;
                continue;
            };
            let shorthand_scheme = !flags && k == "scheme" && kind == "shorthand";
            if (kind != "data" && !shorthand_scheme) || k == "__proto__" || !seen.insert(k) {
                ambiguous = true;
                continue;
            }
            if flags {
                match boolean {
                    Some(true) => {
                        enabled.insert(k);
                    }
                    Some(false) => {}
                    None => bad = true,
                }
            } else {
                match (k, val) {
                    ("scheme", Some(e)) => scheme = self.scheme(e),
                    ("privileges", Some(Expression::ObjectExpression(o))) => {
                        privileges = Some(self.object(o, true, budget, truncated))
                    }
                    _ => bad = true,
                }
            }
        }
        bad |= ambiguous;
        if flags {
            let list = if bad {
                "null".into()
            } else {
                format!(
                    "[{}]",
                    enabled
                        .into_iter()
                        .map(string)
                        .collect::<Vec<_>>()
                        .join(",")
                )
            };
            (
                format!(
                    r#"{{"span":{},"properties":[{}],"enabled":{},"unresolved":{}}}"#,
                    range(Some(obj.span)),
                    props,
                    list,
                    bad
                ),
                bad,
            )
        } else {
            if ambiguous {
                scheme = None;
                privileges = None;
            }
            bad |= scheme.is_none() || privileges.as_ref().is_none_or(|(_, b)| *b);
            (
                format!(
                    r#"{{"span":{},"kind":"object","properties":[{}],"scheme":{},"privileges":{},"unresolved":{}}}"#,
                    range(Some(obj.span)),
                    props,
                    scheme.as_deref().unwrap_or("null"),
                    privileges.as_ref().map_or("null", |(p, _)| p.as_str()),
                    bad
                ),
                bad,
            )
        }
    }
    pub fn extract(&self, args: &[Argument<'_>]) -> Result<String, &'static str> {
        let [Argument::ArrayExpression(arr)] = args else {
            return Ok(r#"{"span":null,"items":[],"truncated":false,"unresolved":true}"#.into());
        };
        let mut out = String::new();
        let mut budget = 256;
        let mut truncated = arr.elements.len() > 64;
        let mut bad = false;
        for (i, e) in arr.elements.iter().take(64).enumerate() {
            if i > 0 {
                out.push(',');
            }
            if let ArrayExpressionElement::ObjectExpression(obj) = e {
                let (item, b) = self.object(obj, false, &mut budget, &mut truncated);
                bad |= b;
                out.push_str(&item);
            } else {
                let kind = match e {
                    ArrayExpressionElement::SpreadElement(_) => "spread",
                    ArrayExpressionElement::Elision(_) => "hole",
                    _ => "dynamic",
                };
                bad = true;
                write!(out,r#"{{"span":{},"kind":"{}","properties":[],"scheme":null,"privileges":null,"unresolved":true}}"#,range(Some(e.span())),kind).unwrap();
            }
        }
        if truncated {
            return Err("resource");
        }
        Ok(format!(
            r#"{{"span":{},"items":[{}],"truncated":{},"unresolved":{}}}"#,
            range(Some(arr.span)),
            out,
            truncated,
            bad || truncated
        ))
    }
}
