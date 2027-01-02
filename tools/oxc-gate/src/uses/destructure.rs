use super::options::key_name;
use oxc_ast::ast::BindingPattern;
use oxc_span::{GetSpan, Span};
use std::collections::{HashMap, HashSet};

// Return each local token's original key. Complex siblings veto the entire
// declarator. Retain outer key positions even for nested/defaulted bindings.
pub fn keys(pattern: &BindingPattern<'_>, source: &str) -> (HashMap<u32, Span>, bool) {
    let mut keys = HashMap::new();
    let BindingPattern::ObjectPattern(obj) = pattern else {
        return (keys, false);
    };
    let mut seen = HashSet::new();
    let mut simple = obj.rest.is_none();
    for prop in &obj.properties {
        let name = key_name(&prop.key, source);
        simple &= !prop.key.is_computed()
            && matches!(prop.value, BindingPattern::BindingIdentifier(_))
            && name.is_some_and(|s| {
                !s.is_empty()
                    && s.len() <= 256
                    && s != "__proto__"
                    && !s.bytes().any(|b| b < 32 || b == b'"')
                    && seen.insert(s)
            });
        for b in prop.value.get_binding_identifiers() {
            keys.insert(b.span.start, prop.key.span());
        }
    }
    (keys, simple)
}
