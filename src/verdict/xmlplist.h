/* xmlplist.h -- an XML property list into bplist.h's tree. */
#ifndef DRYDOCK_VERDICT_XMLPLIST_H
#define DRYDOCK_VERDICT_XMLPLIST_H

#include <stddef.h>
#include <stdint.h>

#include "resources/bplist.h"

/* An XML property list (plist DTD 1.0: dict, array, string, integer, real, true, false, date, data) into bplist.h's
 * tree, a date as its string. The <plist> element around the value is optional. Read: an optional UTF-8 byte order
 * mark, the XML declaration and other processing instructions, a DOCTYPE without an internal subset, comments, CDATA
 * sections, the five predefined entities and character references, decimal or 0x integers in int64_t, and base64
 * data. A key twice in one dict is kept twice, in order: CoreFoundation keeps the last. Nesting deeper than 512, any
 * other element, entity or markup, bytes that are not UTF-8, and anything after the value but whitespace and comments
 * are malformed. 0, or 4 with *root NULL and why = "malformed-xml-plist: <what> at <offset>" ("out of memory" when it
 * is that). */
#define VD_XMLPLIST_MAX_DEPTH 512
int vd_xmlplist_read(const uint8_t *buf, size_t n, BpNode **root, char *why, size_t whysz);

/* As above, without diagnostics. For inferring entitlement declarations, allow
 * only familiar UTF-8 XML 1.0 declarations, XML 1.0 characters, a single
 * optional plist DOCTYPE and the optional version="1.0" attribute on plist. */
int vd_xmlplist_read_entitlements(const uint8_t *buf, size_t n, BpNode **root);

#endif
