#include "electron/uses_json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            fprintf(stderr, "failed at %d: %s\n", __LINE__, #expr);                                \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
#define FRAME(status, rows)                                                                        \
    "{\"status\":\"" status "\",\"coverage_closed\":false,\"uses\":[" rows "]}\n"
#define SCRIPT                                                                                     \
    "\"start\":29,\"literal\":[17,27],\"declaration_span\":[0,29],"                                \
    "\"binding_span\":[6,8],\"receiver_span\":[29,31],"
#define CALL                                                                                       \
    "{" SCRIPT "\"end\":42,\"invocation\":\"call\",\"callee_span\":[29,40],\"arguments\":[],"      \
    "\"options\":null,\"disposition\":\"attributed\",\"reason\":null,\"owner\":\"app\","           \
    "\"member\":\".quit\",\"owner_span\":[32,35],\"member_span\":[36,40]}"
#define REQUIRE_NS "const ns=require('electron');"
static const char script[] = REQUIRE_NS "ns.app.quit()";
static const char call[] = FRAME("parsed", CALL);

static int accepts(const char *wire, int code, const char *src, const char *mode) {
    json_t *v = euj_parse(wire, strlen(wire), code, (const unsigned char *)src, strlen(src), mode);
    if (!v)
        return 0;
    json_decref(v);
    return 1;
}

static void reject_change(const char *wire, const char *src, const char *mode, const char *from,
                          const char *to) {
    const char *part = strstr(wire, from);
    CHECK(part);
    char *buf = malloc(strlen(wire) + strlen(to) + 1);
    CHECK(buf);
    memcpy(buf, wire, part - wire);
    strcpy(buf + (part - wire), to);
    strcat(buf, part + strlen(from));
    CHECK(!accepts(buf, 0, src, mode));
    free(buf);
}

static void framing(void) {
    CHECK(accepts(FRAME("parsed", ""), 0, "", "script"));
    CHECK(accepts(FRAME("invalid", ""), 1, "let =", "module"));
    CHECK(accepts(FRAME("unread", ""), 1, "\xff", "module"));
    CHECK(accepts(FRAME("resource", ""), 2, "", "script"));
    CHECK(!accepts(FRAME("resource", ""), 1, "", "script"));
    CHECK(!accepts(FRAME("parsed", ""), 0, "\xff", "module"));
    CHECK(!accepts(FRAME("invalid", CALL), 1, script, "script"));
    CHECK(!accepts(call, 1, script, "script"));
    CHECK(!accepts(call, 0, script, "module"));
    CHECK(!accepts(call, 0, script, "esm"));
    CHECK(!euj_parse(call, strlen(call) - 1, 0, (const unsigned char *)script, strlen(script),
                     "script"));
    CHECK(!euj_parse(call, (16u << 20) + 1, 0, NULL, 0, "script"));
    CHECK(
        !euj_parse(call, strlen(call), 0, (const unsigned char *)script, (2u << 20) + 1, "script"));
    CHECK(!accepts(FRAME("parsed", "") "\n", 0, "", "script"));
    CHECK(!accepts(FRAME("parsed", "") FRAME("parsed", ""), 0, "", "script"));
    CHECK(accepts(call, 0, script, "script"));
    reject_change(call, script, "script", "parsed", "parsed\\u0000suffix");
    reject_change(call, script, "script", ".quit", ".quit\\u0000suffix");
    reject_change(call, script, "script", "\"app\"", "\"app\\u0000suffix\"");
    CHECK(!accepts(FRAME("parsed", CALL "," CALL), 0, script, "script"));
    CHECK(!accepts(call, 0, REQUIRE_NS "ns+app.quit()", "script"));
    CHECK(!accepts(call, 0, REQUIRE_NS "ns.app+quit()", "script"));
    CHECK(!accepts(call, 0, REQUIRE_NS "ns.app.hide()", "script"));
    CHECK(!accepts(call, 0, REQUIRE_NS "ns.app.quit(", "script"));
    CHECK(!accepts(call, 0, REQUIRE_NS "ns.apπquit()", "script"));
    const char *changes[][2] = {{"false", "true"},
                                {"false", " false"},
                                {"false", "false,\"uses\":[]"},
                                {"false", "false,\"destructured_truncated\":true"},
                                {"29,40", "29,43"},
                                {"29,40", "29,29"},
                                {"29,40", "29,40,40"},
                                {"29,40", "29.0,40"},
                                {"29,40", "-1,40"},
                                {"29,40", "29,39"},
                                {"17,27", "16,27"},
                                {"0,29", "7,29"},
                                {"6,8", "5,8"},
                                {"32,35", "36,40"},
                                {".quit", ".quit\\u0000x"},
                                {"app", "ipc"},
                                {"call", "new"},
                                {"attributed", "unresolved"},
                                {"\"reason\":null", "\"reason\":\"optional\""},
                                {"\".quit\"", "null"},
                                {"\"options\":null", "\"options\":{}"},
                                {"\"arguments\":[]", "\"arguments\":null"}};
    for (size_t i = 0; i < sizeof(changes) / sizeof(*changes); i++)
        reject_change(call, script, "script", changes[i][0], changes[i][1]);
}

static void provenance(void) {
    const char *optional = FRAME(
        "parsed",
        "{" SCRIPT "\"end\":44,\"invocation\":\"call\",\"callee_span\":[29,40],\"arguments\":[],"
        "\"options\":null,\"disposition\":\"unresolved\",\"reason\":\"optional\","
        "\"owner\":null,\"member\":null,\"owner_span\":null,\"member_span\":null}");
    const char *optional_src = REQUIRE_NS "ns.app.quit?.()";
    CHECK(accepts(optional, 0, optional_src, "script"));
    reject_change(call, optional_src, "script", "42", "44");
    CHECK(!accepts(call, 0, "const ns=factory('electron');ns.app.quit()", "script"));
    const char *commented =
        FRAME("parsed", "{\"start\":48,\"end\":65,\"literal\":[34,44],\"declaration_span\":[0,48],"
                        "\"binding_span\":[6,8],\"receiver_span\":[48,50],\"invocation\":\"call\","
                        "\"callee_span\":[48,59],\"arguments\":[],\"options\":null,"
                        "\"disposition\":\"attributed\",\"reason\":null,\"owner\":\"app\","
                        "\"member\":\".quit\",\"owner_span\":[51,54],\"member_span\":[55,59]}");
    CHECK(accepts(commented, 0,
                  "const ns=/*a*/require //x\n( /*z*/ 'electron', );ns.app.quit/**/()", "script"));
    CHECK(!accepts(commented, 0,
                   "const ns=/*a*/require //x\n( /*z*/ 'electron',x);ns.app.quit/**/()", "script"));
    CHECK(!accepts(commented, 0,
                   "const ns=/*a*/factory //x\n( /*z*/ 'electron', );ns.app.quit/**/()", "script"));
    const char *named = FRAME(
        "parsed",
        "{\"start\":41,\"end\":51,\"literal\":[29,39],\"declaration_span\":[0,41],"
        "\"binding_span\":[7,10],\"receiver_span\":[41,44],\"destructured\":true,"
        "\"export_span\":[7,10],\"method_span\":[45,49],\"invocation\":\"call\","
        "\"callee_span\":[41,49],\"arguments\":[],\"options\":null,\"disposition\":\"attributed\","
        "\"reason\":null,\"owner\":\"app\",\"member\":\".quit\",\"owner_span\":[7,10],\"member_"
        "span\":[45,49]}");
    CHECK(accepts(named, 0, "const {app, '}' : z}=require('electron');app.quit()", "script"));
    CHECK(!accepts(named, 0, "const {app, '}' : z}=factory('electron');app.quit()", "script"));
}

static void html_comments(void) {
#define NS "const e=require('electron');e."
#define HTML_ROW(end, callee, owner, member)                                                        \
    FRAME("parsed", "{\"start\":28,\"end\":" end ",\"literal\":[16,26],\"declaration_span\":[0,28],"    \
                    "\"binding_span\":[6,7],\"receiver_span\":[28,29],\"invocation\":\"call\","           \
                    "\"callee_span\":[28," callee "],\"arguments\":[],\"options\":null,"                 \
                    "\"disposition\":\"attributed\",\"reason\":null,\"owner\":\"a\",\"member\":\".b\","     \
                    "\"owner_span\":" owner ",\"member_span\":" member "}")
    const char *member = HTML_ROW("40", "38", "[35,36]", "[37,38]");
    const char *args = HTML_ROW("40", "33", "[30,31]", "[32,33]");
    CHECK(accepts(member, 0, NS "<!--\na.b()", "script"));
    CHECK(accepts(member, 0, NS "\n-->\na.b()", "script"));
    CHECK(!accepts(member, 0, NS " -->\na.b()", "script"));
    CHECK(accepts(args, 0, NS "a.b\n-->\n()", "script"));
    CHECK(!accepts(args, 0, NS "a.b -->\n()", "script"));
    const char *block = HTML_ROW("44", "33", "[30,31]", "[32,33]");
    CHECK(accepts(block, 0, NS "a.b/*\n*/-->\n()", "script"));
    CHECK(accepts(block, 0, NS "a.b\n/**/-->\n()", "script"));
    CHECK(!accepts(block, 0, NS "a.b/* */-->\n()", "script"));
#undef HTML_ROW
#undef NS
    const char *module =
        FRAME("parsed", "{\"start\":27,\"end\":37,\"literal\":[16,26],\"declaration_span\":[0,27],"
                        "\"binding_span\":[8,9],\"receiver_span\":[27,28],\"esm_named\":true,"
                        "\"export_span\":[8,9],\"method_span\":[29,30],\"invocation\":\"call\","
                        "\"callee_span\":[27,30],\"arguments\":[],\"options\":null,"
                        "\"disposition\":\"attributed\",\"reason\":null,\"owner\":\"a\","
                        "\"member\":\".b\",\"owner_span\":[8,9],\"member_span\":[29,30]}");
    CHECK(accepts(module, 0, "import {a} from 'electron';a.b/*x*/()", "module"));
    CHECK(!accepts(module, 0, "import {a} from 'electron';a.b<!--\n()", "module"));
    CHECK(!accepts(module, 0, "import {a} from 'electron';a.b\n-->\n()", "module"));
}

static void constructor(void) {
    const char *src = "import {BrowserWindow as W} from 'electron';new W({show:false})";
    const char *wire =
        FRAME("parsed",
              "{\"start\":44,\"end\":63,\"literal\":[33,43],\"declaration_span\":[0,44],"
              "\"binding_span\":[25,26],\"receiver_span\":[48,49],\"esm_named\":true,"
              "\"export_span\":[8,21],\"method_span\":null,\"invocation\":\"new\","
              "\"callee_span\":[48,49],\"arguments\":[{\"span\":[50,62],\"spread\":false,\"value\":"
              "\"unknown\"}],"
              "\"options\":{\"span\":[50,62],\"properties\":[{\"span\":[51,61],\"kind\":\"data\","
              "\"computed\":false,\"key\":\"show\",\"key_span\":[51,55],\"value_kind\":\"boolean\","
              "\"value_span\":[56,61],\"web_preferences\":null}],\"truncated\":false},"
              "\"disposition\":\"attributed\",\"reason\":null,\"owner\":\"BrowserWindow\","
              "\"member\":null,\"owner_span\":[8,21],\"member_span\":null}");
    CHECK(accepts(wire, 0, src, "module"));
    reject_change(wire, src, "module", "8,21", "8,20");
    reject_change(wire, src, "module", "50,62", "50,63");
    reject_change(wire, src, "module", "56,61", "56,62");
    reject_change(wire, src, "module", "show", "hide");
    reject_change(wire, src, "module", "new", "call");
    reject_change(wire, src, "module", "truncated\":false", "truncated\":true");
}

static void command(void) {
    const char *src = REQUIRE_NS "ns.app.commandLine.appendSwitch  ('a')";
    const char *wire = FRAME(
        "parsed",
        "{" SCRIPT
        "\"end\":47,\"invocation\":null,\"callee_span\":null,\"arguments\":null,\"options\":null,"
        "\"command_line\":{\"method\":\"appendSwitch\",\"span\":[29,67],\"callee_span\":[29,60],"
        "\"receiver_span\":[29,47],\"app_span\":[32,35],\"command_line_span\":[36,47],"
        "\"method_span\":[48,60],\"arguments\":[{\"span\":[63,66],\"spread\":false,"
        "\"kind\":\"literal\",\"text\":\"a\"}],\"truncated\":false,"
        "\"name\":{\"kind\":\"literal\",\"text\":\"a\",\"span\":[63,66]},"
        "\"value\":{\"kind\":\"missing\",\"span\":null,\"text\":null},\"argument\":null},"
        "\"disposition\":\"unresolved\",\"reason\":\"noncall\",\"owner\":null,\"member\":null,"
        "\"owner_span\":null,\"member_span\":null}");
    CHECK(accepts(wire, 0, src, "script"));
    reject_change(wire, src, "script", "6,8", "6,7");
    CHECK(!accepts(wire, 0, REQUIRE_NS "ns.app.commandLine.appendSwitch(1,'a')", "script"));
    CHECK(!accepts(wire, 0, REQUIRE_NS "ns.app.commandLine.appendSwitch?.('a')", "script"));
    reject_change(wire, src, "script", "missing", "unknown");
    reject_change(wire, src, "script", "63,66", "62,66");
    reject_change(wire, src, "script", "noncall", "optional");
    reject_change(wire, src, "script", "truncated\":false", "truncated\":true");
}

static void registration(void) {
    const char *src =
        REQUIRE_NS "ns.protocol.registerSchemesAsPrivileged([{scheme:'wx',privileges:{ok:true}}])";
    const char *wire = FRAME(
        "parsed",
        "{" SCRIPT "\"end\":106,\"invocation\":\"call\",\"callee_span\":[29,68],"
        "\"arguments\":[{\"span\":[69,105],\"spread\":false,\"value\":\"unknown\"}],\"options\":"
        "null,"
        "\"schemes\":{\"span\":[69,105],\"items\":[{\"span\":[70,104],\"kind\":\"object\","
        "\"properties\":[{\"span\":[71,82],\"kind\":\"data\",\"key\":\"scheme\",\"key_span\":[71,"
        "77],"
        "\"value_span\":[78,82],\"boolean\":null},{\"span\":[83,103],\"kind\":\"data\","
        "\"key\":\"privileges\",\"key_span\":[83,93],\"value_span\":[94,103],\"boolean\":null}],"
        "\"scheme\":{\"name\":\"wx\",\"origin\":\"literal\",\"span\":[78,82],\"declaration_span\":"
        "null,"
        "\"binding_span\":null,\"literal_span\":[78,82]},\"privileges\":{\"span\":[94,103],"
        "\"properties\":[{\"span\":[95,102],\"kind\":\"data\",\"key\":\"ok\",\"key_span\":[95,97],"
        "\"value_span\":[98,102],\"boolean\":true}],\"enabled\":[\"ok\"],\"unresolved\":false},"
        "\"unresolved\":false}],\"truncated\":false,\"unresolved\":false},"
        "\"disposition\":\"attributed\",\"reason\":null,\"owner\":\"protocol\","
        "\"member\":\".registerSchemesAsPrivileged\",\"owner_span\":[32,40],\"member_span\":[41,68]"
        "}");
    CHECK(accepts(wire, 0, src, "script"));
    reject_change(wire, src, "script", "wx", "wy");
    reject_change(wire, src, "script", "98,102", "98,103");
    reject_change(wire, src, "script", "[\"ok\"]", "[]");
    reject_change(wire, src, "script", "truncated\":false", "truncated\":true");
}

static void instance(void) {
    const char *src = REQUIRE_NS "w;const w=new ns.BrowserWindow();pass(w);"
                                 "w.webContents.on('will-attach-webview',()=>{});w.loadURL(url);";
    const char *wire = FRAME("parsed",
        "{\"start\":39,\"end\":61,\"literal\":[17,27],\"declaration_span\":[0,29],"
        "\"binding_span\":[6,8],\"receiver_span\":[43,45],\"invocation\":\"new\","
        "\"callee_span\":[43,59],\"arguments\":[],\"options\":null,"
        "\"disposition\":\"attributed\",\"reason\":null,\"owner\":\"BrowserWindow\","
        "\"member\":null,\"owner_span\":[46,59],\"member_span\":null,"
        "\"instance\":{\"declaration_span\":[37,61],\"binding_span\":[37,38],\"references\":["
        "{\"receiver_span\":[29,30],\"kind\":\"unresolved\",\"call_span\":null,\"arguments\":[]},"
        "{\"receiver_span\":[67,68],\"kind\":\"escape\",\"call_span\":null,\"arguments\":[]},"
        "{\"receiver_span\":[70,71],\"kind\":\"will-attach-webview\",\"call_span\":[70,116],"
        "\"arguments\":[[87,108],[109,115]]},"
        "{\"receiver_span\":[117,118],\"kind\":\"loadURL\",\"call_span\":[117,131],"
        "\"arguments\":[[127,130]]}]}}");
    CHECK(accepts(wire, 0, src, "script"));
    reject_change(wire, src, "script", "[37,61]", "[37,62]");
    reject_change(wire, src, "script", "[37,38]", "[37,39]");
    reject_change(wire, src, "script", "[67,68]", "[29,30]");
    reject_change(wire, src, "script", "[67,68]", "[37,38]");
    reject_change(wire, src, "script", "[67,68]", "[66,67]");
    reject_change(wire, src, "script", "escape", "other");
    reject_change(wire, src, "script", "escape", "loadURL");
    reject_change(wire, src, "script", "[70,116]", "[70,131]");
    reject_change(wire, src, "script", "[87,108]", "[88,108]");
    reject_change(wire, src, "script", "[109,115]", "[109,114]");
    reject_change(wire, src, "script", "[127,130]", "[127,129]");
    reject_change(wire, src, "script", "[117,131]", "[117,132]");
    reject_change(wire, src, "script", "\"references\"", "\"extra\":0,\"references\"");
    reject_change(call, script, "script", "\"options\"", "\"instance\":{},\"options\"");
    /* Include escaped identifiers and the top-level use in the reference budget. */
    json_t *doc = json_loads(wire, 0, NULL);
    json_t *row = json_array_get(json_object_get(doc, "uses"), 0);
    json_t *refs = json_object_get(json_object_get(row, "instance"), "references");
    char source[4096];
    int n = snprintf(source, sizeof(source), "%s\\u0077;\\u{77};", src);
    CHECK(n == 146);
    for (int i = 0; i < 1024 - 4; i++) {
        int start = i < 2 ? 132 + 7*i : n;
        if (i >= 2) {
            source[n++] = 'w';
            source[n++] = ';';
            source[n] = 0;
        }
        CHECK(!json_array_append_new(refs, json_pack("{s:[i,i],s:s,s:n,s:[]}", "receiver_span",
              start, i < 2 ? start + 6 : start + 1, "kind", "unresolved", "call_span", "arguments")));
        if (i == 1 || i >= 1018) {
            char *buf = json_dumps(doc, JSON_COMPACT);
            CHECK(buf);
            char *frame = realloc(buf, strlen(buf) + 2);
            CHECK(frame);
            strcat(frame, "\n");
            CHECK(accepts(frame, 0, source, "script") == (i < 1019));
            if (i == 1) {
                source[137] = '8';
                CHECK(!accepts(frame, 0, source, "script"));
                source[137] = '7';
                reject_change(frame, source, "script", "[132,138]", "[132,145]");
            }
            free(frame);
        }
    }
    json_decref(doc);
}


static void contents_listener(void) {
    const char *src = "import {app} from 'electron';pass(app);app.on('web-contents-created',"
                      "(e,c)=>c.on('will-attach-webview',()=>{}));";
    const char *wire = FRAME("parsed",
        "{\"start\":39,\"end\":111,\"literal\":[18,28],\"declaration_span\":[0,29],"
        "\"binding_span\":[8,11],\"receiver_span\":[39,42],\"esm_named\":true,"
        "\"export_span\":[8,11],\"method_span\":[43,45],\"invocation\":\"call\","
        "\"callee_span\":[39,45],\"arguments\":["
        "{\"span\":[46,68],\"spread\":false,\"value\":\"unknown\"},"
        "{\"span\":[69,110],\"spread\":false,\"value\":\"unknown\"}],"
        "\"options\":null,\"disposition\":\"unresolved\",\"reason\":\"namespace_escape\","
        "\"owner\":null,\"member\":null,\"owner_span\":null,\"member_span\":null,"
        "\"web_contents_created\":{\"first_parameter_span\":[70,71],\"binding_span\":[72,73],\"references\":["
        "{\"receiver_span\":[76,77],\"kind\":\"will-attach-webview\",\"call_span\":[76,110],"
        "\"arguments\":[[81,102],[103,109]]}]}}");
    /* Make the parameter two bytes long
     * and remove the reference. Its suffix alone must not qualify. */
    char unused[160];
    strcpy(unused, src);
    strcpy(unused + 72, "bc)=>{});");
    json_t *doc = json_loads(wire, 0, NULL);
    json_t *row = json_array_get(json_object_get(doc, "uses"), 0);
    json_t *obj = json_object_get(row, "web_contents_created");
    CHECK(!json_object_set_new(row, "end", json_integer(80)));
    CHECK(!json_object_set_new(json_array_get(json_object_get(row, "arguments"), 1),
                               "span", json_pack("[i,i]", 69, 79)));
    CHECK(!json_object_set_new(obj, "binding_span", json_pack("[i,i]", 72, 74)));
    CHECK(!json_array_clear(json_object_get(obj, "references")));
    char *buf = json_dumps(doc, JSON_COMPACT);
    CHECK(buf);
    char *frame = realloc(buf, strlen(buf) + 2);
    CHECK(frame);
    strcat(frame, "\n");
    CHECK(accepts(frame, 0, unused, "module"));
    reject_change(frame, unused, "module", "[72,74]", "[73,74]");
    free(frame);
    json_decref(doc);
    CHECK(accepts(wire, 0, src, "module"));
    reject_change(wire, src, "module", "[70,71]", "[70,72]");
    reject_change(wire, src, "module", "[72,73]", "[70,71]");
    reject_change(wire, src, "module", "[76,77]", "[72,73]");
    reject_change(wire, src, "module", "[76,110]", "[76,111]");
    reject_change(wire, src, "module", "[81,102]", "[82,102]");
    reject_change(wire, src, "module", "[103,109]", "[103,108]");
    reject_change(wire, src, "module", "[46,68]", "[46,67]");
    reject_change(wire, src, "module", "[69,110]", "[69,109]");
    reject_change(wire, src, "module", "[43,45]", "[43,44]");
    reject_change(wire, src, "module", "[8,11]", "[8,10]");
    reject_change(wire, src, "module", "namespace_escape", "computed");
    reject_change(wire, src, "module", "will-attach-webview", "loadURL");
    reject_change(wire, src, "module", "\"references\"", "\"extra\":1,\"references\"");
    reject_change(call, script, "script", "\"options\"", "\"web_contents_created\":{},\"options\"");
}


static void rejection(void) {
    const char *src = "import {app} from 'electron';pass(app);app.on('web-contents-created',"
                      "(e,c)=>c.on('will-attach-webview',(ev,p)=>{if(ok){ev.preventDefault();return;}next();}));";
    const char *wire = FRAME("parsed",
        "{\"start\":39,\"end\":157,\"literal\":[18,28],\"declaration_span\":[0,29],"
        "\"binding_span\":[8,11],\"receiver_span\":[39,42],\"esm_named\":true,"
        "\"export_span\":[8,11],\"method_span\":[43,45],\"invocation\":\"call\","
        "\"callee_span\":[39,45],\"arguments\":["
        "{\"span\":[46,68],\"spread\":false,\"value\":\"unknown\"},"
        "{\"span\":[69,156],\"spread\":false,\"value\":\"unknown\"}],"
        "\"options\":null,\"disposition\":\"unresolved\",\"reason\":\"namespace_escape\","
        "\"owner\":null,\"member\":null,\"owner_span\":null,\"member_span\":null,"
        "\"web_contents_created\":{\"first_parameter_span\":[70,71],\"binding_span\":[72,73],"
        "\"references\":[{\"receiver_span\":[76,77],\"kind\":\"will-attach-webview\","
        "\"call_span\":[76,156],\"arguments\":[[81,102],[103,155]],"
        "\"rejection\":{\"binding_span\":[104,106],\"receiver_span\":[119,121],"
        "\"call_span\":[119,138],\"condition_span\":[115,117],\"return_span\":[139,146],"
        "\"body_span\":[111,155]}}]}}");
    CHECK(accepts(wire, 0, src, "module"));
    reject_change(wire, src, "module", "[104,106]", "[105,106]");
    reject_change(wire, src, "module", "[119,121]", "[104,106]");
    reject_change(wire, src, "module", "[119,138]", "[119,139]");
    reject_change(wire, src, "module", "[115,117]", "[115,116]");
    reject_change(wire, src, "module", "[115,117]", "null");
    reject_change(wire, src, "module", "[139,146]", "null");
    reject_change(wire, src, "module", "[139,146]", "[139,145]");
    reject_change(wire, src, "module", "[111,155]", "[111,147]");
    reject_change(wire, src, "module", "\"body_span\"", "\"safe\":true,\"body_span\"");
    char altered[200];
    strcpy(altered, src);
    altered[116] = ' ';
    CHECK(!accepts(wire, 0, altered, "module"));
    strcpy(altered, src);
    memcpy(altered + 122, "preventDefaulx", 14);
    CHECK(!accepts(wire, 0, altered, "module"));
    strcpy(altered, src);
    memcpy(altered + 147, "else {}", 7);
    CHECK(!accepts(wire, 0, altered, "module"));
}

static void guest_writes(void) {
    const char *src = "import {app} from 'electron';pass(app);app.on('web-contents-created',"
                      "(e,c)=>c.on('will-attach-webview',(ev,p,q)=>{if(ok){ev.preventDefault();return;}p.x=true;delete q.y;p.x=f();}));";
    const char *wire = FRAME("parsed",
        "{\"start\":39,\"end\":180,\"literal\":[18,28],\"declaration_span\":[0,29],"
        "\"binding_span\":[8,11],\"receiver_span\":[39,42],\"esm_named\":true,"
        "\"export_span\":[8,11],\"method_span\":[43,45],\"invocation\":\"call\","
        "\"callee_span\":[39,45],\"arguments\":["
        "{\"span\":[46,68],\"spread\":false,\"value\":\"unknown\"},"
        "{\"span\":[69,179],\"spread\":false,\"value\":\"unknown\"}],"
        "\"options\":null,\"disposition\":\"unresolved\",\"reason\":\"namespace_escape\","
        "\"owner\":null,\"member\":null,\"owner_span\":null,\"member_span\":null,"
        "\"web_contents_created\":{\"first_parameter_span\":[70,71],\"binding_span\":[72,73],"
        "\"references\":[{\"receiver_span\":[76,77],\"kind\":\"will-attach-webview\","
        "\"call_span\":[76,179],\"arguments\":[[81,102],[103,178]],"
        "\"rejection\":{\"binding_span\":[104,106],\"receiver_span\":[121,123],"
        "\"call_span\":[121,140],\"condition_span\":[117,119],\"return_span\":[141,148],"
        "\"body_span\":[113,178]},"
        "\"guest_writes\":{\"preferences_binding_span\":[107,108],\"params_binding_span\":[109,110],"
        "\"intervening_span\":null,\"items\":["
        "{\"target\":\"preferences\",\"op\":\"assign\",\"span\":[149,158],"
        "\"receiver_span\":[149,150],\"key_span\":[151,152],\"value_kind\":\"boolean\",\"value_span\":[153,157]},"
        "{\"target\":\"params\",\"op\":\"delete\",\"span\":[158,169],"
        "\"receiver_span\":[165,166],\"key_span\":[167,168],\"value_kind\":null,\"value_span\":null},"
        "{\"target\":\"preferences\",\"op\":\"assign\",\"span\":[169,177],"
        "\"receiver_span\":[169,170],\"key_span\":[171,172],\"value_kind\":\"dynamic\",\"value_span\":[173,176]}]}}]}}");
    CHECK(accepts(wire, 0, src, "module"));
    reject_change(wire, src, "module", "[107,108]", "[109,110]");
    /* The following operation requires either a semicolon or a line break. */
    char asi[256], no_semi[2048];
    strcpy(asi, src);
    strcpy(no_semi, wire);
    char *cut = strstr(no_semi, "[149,158]");
    CHECK(cut);
    cut[7] = '7';
    asi[157] = '\n';
    CHECK(accepts(no_semi, 0, asi, "module"));
    asi[157] = ' ';
    CHECK(!accepts(no_semi, 0, asi, "module"));
    reject_change(wire, src, "module", "[149,158]", "[149,157]");
    reject_change(wire, src, "module", "[151,152]", "[151,153]");
    reject_change(wire, src, "module", "[153,157]", "[153,156]");
    reject_change(wire, src, "module", "[173,176]", "[173,175]");
    reject_change(wire, src, "module", "boolean", "dynamic");
    reject_change(wire, src, "module", "\"params\"", "\"preferences\"");
    reject_change(wire, src, "module", "\"delete\"", "\"assign\"");
    reject_change(wire, src, "module", "\"items\"", "\"extra\":0,\"items\"");
}

static void preload(void) {
    static const char src[] =
        "const e=require('electron');function f(){return path.join(__dirname,'x.js');"
        "}new e.BrowserWindow(       {webPreferences:       {preload:      f()         }}       )";
    static const char wire[] =
        "{\"status\":\"parsed\",\"coverage_closed\":false,\"uses\":[{\"start\":77,\"end\":164,"
        "\"literal\":[16,26],\"declaration_span\":[0,28],\"binding_span\":[6,7],\"receiver_span\":[81,"
        "82],\"invocation\":\"new\",\"callee_span\":[81,96],\"arguments\":[{\"span\":[104,156],"
        "\"spread\":false,\"value\":\"unknown\"}],\"options\":{\"span\":[104,156],"
        "\"properties\":[{\"span\":[105,155],\"kind\":\"data\",\"computed\":false,"
        "\"key\":\"webPreferences\",\"key_span\":[105,119],\"value_kind\":\"object\",\"value_span\":[127,"
        "155],\"web_preferences\":{\"span\":[127,155],\"properties\":[{\"span\":[128,145],"
        "\"kind\":\"data\",\"computed\":false,\"key\":\"preload\",\"key_span\":[128,135],"
        "\"value_kind\":\"dynamic\",\"value_span\":[142,145],\"web_preferences\":null,"
        "\"preload_expression\":{\"kind\":\"helper_join\",\"dirname_span\":[58,67],"
        "\"component_span\":[69,73],\"callee_span\":[142,143],\"declaration_span\":[28,77],"
        "\"binding_span\":[37,38],\"return_span\":[41,76],\"join_span\":[48,75]}}],"
        "\"truncated\":false}}],\"truncated\":false},\"disposition\":\"attributed\",\"reason\":null,"
        "\"owner\":\"BrowserWindow\",\"member\":null,\"owner_span\":[83,96],\"member_span\":null}]}\n";
    CHECK(accepts(wire, 0, src, "script"));
    {
        char bad[sizeof src];
        memcpy(bad, src, sizeof src);
        memcpy(bad + 97, "other||{web", 11);
        CHECK(!accepts(wire, 0, bad, "script"));
    }
    {
        char bad[sizeof src];
        memcpy(bad, src, sizeof src);
        memcpy(bad + 156, " +other)", 8);
        CHECK(!accepts(wire, 0, bad, "script"));
    }
    {
        char bad[sizeof src];
        memcpy(bad, src, sizeof src);
        memcpy(bad + 120, "other||{preload", 15);
        CHECK(!accepts(wire, 0, bad, "script"));
    }
    {
        char bad[sizeof src];
        memcpy(bad, src, sizeof src);
        memcpy(bad + 136, "other.f()", 9);
        CHECK(!accepts(wire, 0, bad, "script"));
    }
    {
        char bad[sizeof src];
        memcpy(bad, src, sizeof src);
        memcpy(bad + 145, " +suffix }}", 11);
        CHECK(!accepts(wire, 0, bad, "script"));
    }
    {
        char bad[sizeof src];
        memcpy(bad, src, sizeof src);
        memcpy(bad + 145, ",...later}}", 11);
        CHECK(!accepts(wire, 0, bad, "script"));
    }
    {
        char bad[sizeof src];
        memcpy(bad, src, sizeof src);
        memcpy(bad + 41, "return\npath", 11);
        CHECK(!accepts(wire, 0, bad, "script"));
    }
    {
        char bad[sizeof src];
        memcpy(bad, src, sizeof src);
        memcpy(bad + 69, "x/js", 4);
        CHECK(!accepts(wire, 0, bad, "script"));
    }
}

static void assigned_options(void) {
    const char src[] =
        "const e=require('electron');let o=Object.assign({},opt);o.x=o.y;f(o);new e.BrowserWindow(o)";
    const char wire[] =
        "{\"status\":\"parsed\",\"coverage_closed\":false,\"uses\":[{\"start\":69,\"end\":91,"
        "\"literal\":[16,26],\"declaration_span\":[0,28],\"binding_span\":[6,7],"
        "\"receiver_span\":[73,74],\"invocation\":\"new\",\"callee_span\":[73,88],"
        "\"arguments\":[{\"span\":[89,90],\"spread\":false,\"value\":\"unknown\"}],"
        "\"options\":null,\"assign_options\":{\"declaration_span\":[32,55],"
        "\"binding_span\":[32,33],\"argument_span\":[89,90],\"call_span\":[34,55],"
        "\"callee_span\":[34,47],\"initial\":{\"span\":[48,50],\"properties\":[],"
        "\"truncated\":false},\"source_span\":[51,54],\"references\":[{\"kind\":\"assign\","
        "\"receiver_span\":[56,57],\"key\":\"x\",\"key_span\":[58,59],\"span\":[56,63]},"
        "{\"kind\":\"read\",\"receiver_span\":[60,61],\"key\":\"y\",\"key_span\":[62,63],"
        "\"span\":[60,63]},{\"kind\":\"other\",\"receiver_span\":[66,67],\"key\":null,"
        "\"key_span\":null,\"span\":[66,67]}]},\"disposition\":\"attributed\",\"reason\":null,"
        "\"owner\":\"BrowserWindow\",\"member\":null,\"owner_span\":[75,88],"
        "\"member_span\":null}]}\n";
    CHECK(accepts(wire, 0, src, "script"));
    reject_change(wire, src, "script",
                  "\"kind\":\"assign\",\"receiver_span\":[56,57],\"key\":\"x\",\"key_span\":[58,59],\"span\":[56,63]",
                  "\"kind\":\"read\",\"receiver_span\":[56,57],\"key\":\"x\",\"key_span\":[58,59],\"span\":[56,59]");
    reject_change(wire, src, "script", "[32,55]", "[32,54]");
    reject_change(wire, src, "script", "[32,33]", "[32,34]");
    reject_change(wire, src, "script", "[34,47]", "[34,46]");
    reject_change(wire, src, "script", "[51,54]", "[51,53]");
    reject_change(wire, src, "script", "[48,50]", "[48,51]");
    reject_change(wire, src, "script", "[56,57]", "[66,67]");
    reject_change(wire, src, "script", "\"assign\"", "\"read\"");
    reject_change(wire, src, "script", "\"y\"", "\"x\"");
    reject_change(wire, src, "script", "\"other\"", "\"read\"");
    reject_change(wire, src, "script", "\"initial\"", "\"bad\":0,\"initial\"");
}

int main(void) {
    assigned_options();
    preload();
    framing();
    provenance();
    html_comments();
    constructor();
    instance();
    contents_listener();
    rejection();
    guest_writes();
    command();
    registration();
    puts("electron uses JSON validation passed");
    return 0;
}
