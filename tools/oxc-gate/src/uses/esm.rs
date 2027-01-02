use super::Alias;
use oxc_ast::ast::{ImportDeclaration, ImportDeclarationSpecifier, ModuleExportName};
use oxc_span::GetSpan;
use oxc_syntax::symbol::SymbolId;
use std::collections::{HashMap, HashSet};

// Only named static imports feed the owner candidates. Spelling alone is
// retained for diagnostics when a nested scope shadows an imported symbol.
pub fn collect<'s>(
    decl: &ImportDeclaration<'s>,
    source: &str,
    exports: &mut HashMap<SymbolId, Option<Alias>>,
    names: &mut HashMap<SymbolId, String>,
    locals: &mut HashSet<&'s str>,
) -> Result<(), &'static str> {
    if decl.source.value != "electron" {
        return Ok(());
    }
    for spec in decl.specifiers.iter().flatten() {
        let ImportDeclarationSpecifier::ImportSpecifier(spec) = spec else {
            continue;
        };
        let key = spec.imported.span();
        let local = &spec.local;
        let sym = local.symbol_id.get().ok_or("unread")?;
        // Aliases can refer to one export via distinct raw token spellings.
        // Use decoded names only for vetoes, never for positive attribution.
        let decoded = match &spec.imported {
            ModuleExportName::IdentifierName(i) => i.name.as_str(),
            ModuleExportName::IdentifierReference(i) => i.name.as_str(),
            ModuleExportName::StringLiteral(l) => l.value.as_str().ok_or("unread")?,
        };
        names.insert(sym, decoded.to_owned());
        let reason = if decl.phase.is_some() || decl.with_clause.is_some() {
            Some("import_attributes")
        } else if !matches!(spec.imported, ModuleExportName::IdentifierName(_))
            || key.source_text(source) == "default"
        {
            Some("unsupported_export")
        } else if [key, local.span, decl.source.span]
            .iter()
            .any(|s| s.source_text(source).contains('\\'))
        {
            Some("escaped_spelling")
        } else if key.size() > 256 {
            Some("export_limit")
        } else {
            None
        };
        locals.insert(local.name.as_str());
        let alias = Alias {
            export: Some(key),
            binding: local.span,
            declaration: decl.span,
            literal: decl.source.span,
            reason,
        };
        exports
            .entry(sym)
            .and_modify(|a| *a = None)
            .or_insert(Some(alias));
    }
    Ok(())
}
