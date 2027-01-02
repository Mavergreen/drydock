//! CLI contract checks. All inputs are inert fixture bytes, never JS execution.
use std::{
    env, fs,
    io::Write,
    path::PathBuf,
    process::Command,
    sync::atomic::{AtomicUsize, Ordering},
};
static NEXT: AtomicUsize = AtomicUsize::new(0);
struct Fixture(PathBuf);
impl Fixture {
    fn new(data: &[u8]) -> Self {
        let dir = env::temp_dir().join(format!(
            "dd-oxc-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir(&dir).unwrap();
        let f = Self(dir.join("input.js"));
        fs::File::create(&f.0).unwrap().write_all(data).unwrap();
        f
    }
    fn query(&self, mode: &str, uses: bool, limit: Option<&str>, code: i32) -> String {
        let mut c = Command::new(env!("CARGO_BIN_EXE_drydock-oxc-gate"));
        c.env_remove("PARSER_MAX_BYTES").arg(&self.0).arg(mode);
        if uses {
            c.arg("--uses");
        }
        if let Some(l) = limit {
            c.env("PARSER_MAX_BYTES", l);
        }
        let out = c.output().unwrap();
        assert_eq!(out.status.code(), Some(code), "{:?}", out.stderr);
        let s = String::from_utf8(out.stdout).unwrap();
        assert!(s.ends_with('\n') && s.matches('\n').count() == 1 && s.len() <= 16 << 20);
        s
    }
}
impl Drop for Fixture {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.0);
        let _ = fs::remove_dir(self.0.parent().unwrap());
    }
}
fn empty(status: &str) -> String {
    format!("{{\"status\":\"{status}\",\"coverage_closed\":false,\"uses\":[]}}\n")
}
#[test]
fn independent_frames() {
    let f = Fixture::new(br#"const ns=require("electron");ns.app.quit()"#);
    assert_eq!(
        f.query("script", false, None, 0),
        concat!(
            r#"{"status":"complete","sites":[{"kind":"require","binding":"bound","start":17,"end":27}]}"#,
            "\n"
        )
    );
    let row = f.query("script", true, None, 0);
    assert_eq!(
        row,
        concat!(
            r#"{"status":"parsed","coverage_closed":false,"uses":[{"start":29,"end":42,"literal":[17,27],"declaration_span":[0,29],"binding_span":[6,8],"receiver_span":[29,31],"invocation":"call","callee_span":[29,40],"arguments":[],"options":null,"disposition":"attributed","reason":null,"owner":"app","member":".quit","owner_span":[32,35],"member_span":[36,40]}]}"#,
            "\n"
        )
    );
    let m=Fixture::new(br#"import {BrowserWindow as W} from "electron";new W({show:false,webPreferences:{sandbox:true}});new W(opts)"#);
    let out = m.query("module", true, None, 0);
    assert_eq!(out.matches(r#""esm_named":true"#).count(), 2);
    assert!(out.contains(r#""key":"sandbox""#) && out.contains(r#""options":null"#));
    assert_eq!(m.query("script", true, None, 1), empty("invalid"));
}
#[test]
fn input_limits_and_status() {
    let f = Fixture::new(b"  ");
    assert_eq!(f.query("script", true, Some("2"), 0), empty("parsed"));
    for limit in ["1", "2097153", "bad"] {
        assert_eq!(f.query("script", true, Some(limit), 2), empty("resource"));
    }
    assert_eq!(f.query("bad", true, None, 2), empty("resource"));
    assert_eq!(
        Fixture::new(b"\xff").query("module", true, None, 1),
        empty("unread")
    );
    assert_eq!(
        Fixture::new(b"let = (").query("script", true, None, 1),
        empty("invalid")
    );
    assert_eq!(
        Fixture::new(&vec![b' '; 2 << 20]).query("module", true, None, 0),
        empty("parsed")
    );
    assert_eq!(
        Fixture::new(&vec![b' '; (2 << 20) + 1]).query("script", true, None, 2),
        empty("resource")
    );
}
#[test]
fn no_partial_results() {
    let head = "const ns=require('electron');const {app}=require('electron');ns.app.quit();";
    let fit = format!("{head}{}", "app.quit();".repeat(1023));
    assert_eq!(
        Fixture::new(fit.as_bytes())
            .query("script", true, None, 0)
            .matches("\"disposition\"")
            .count(),
        1024
    );
    for tail in [
        "app.quit();".repeat(1024),
        format!(
            "new ns.BrowserWindow({{webPreferences:{{{}}}}})",
            "x:1,".repeat(256)
        ),
        format!("ns.app.commandLine.appendSwitch({})", "1,".repeat(65)),
        format!(
            "ns.protocol.registerSchemesAsPrivileged([{}])",
            "x,".repeat(65)
        ),
        format!(
            "ns.protocol.registerSchemesAsPrivileged([{{scheme:'a',privileges:{{{}}}}}])",
            "x:true,".repeat(255)
        ),
    ] {
        assert_eq!(
            Fixture::new(format!("{head}{tail}").as_bytes()).query("script", true, None, 2),
            empty("resource")
        );
    }
}

#[test]
fn ambiguous_initializer_and_binding_guards() {
    let keys = (0..128)
        .map(|i| format!("a{i}"))
        .collect::<Vec<_>>()
        .join(",");
    let alternatives = vec!["require('electron')"; 128].join(",");
    let f = Fixture::new(format!("const {{{keys}}}=({alternatives});a0.f();a127.f()").as_bytes());
    assert_eq!(
        f.query("script", true, None, 0)
            .matches(r#""reason":"ambiguous_initializer""#)
            .count(),
        2
    );
    let f = Fixture::new(
        "/*π*/const {app:a}=require('electron');function f(a){a.quit()}a.quit()".as_bytes(),
    );
    let out = f.query("script", true, None, 0);
    assert!(out.contains(r#""reason":"shadowed_alias""#));
    assert!(out.contains(r#""owner":"app","member":".quit""#));
    let f = Fixture::new(br#"import {app as a,"app" as b} from "electron";b.quit=fake;a.quit()"#);
    assert!(
        f.query("module", true, None, 0)
            .contains(r#""reason":"export_hazard""#)
    );
}

#[test]
fn nested_evidence() {
    let f=Fixture::new(br#"const ns=require('electron');const S="demo";ns.app.commandLine.appendSwitch("a");ns.protocol.registerSchemesAsPrivileged([{scheme:S,privileges:{standard:true,secure:true,other:false}}])"#);
    let out = f.query("script", true, None, 0);
    assert!(out.contains(r#""command_line":{"method":"appendSwitch""#));
    assert!(out.contains(r#""value":{"kind":"missing""#));
    assert!(out.contains(r#""origin":"const""#));
    assert!(out.contains(r#""enabled":["secure","standard"]"#));
}

#[test]
fn io_errors_keep_each_protocol() {
    let f = Fixture::new(b"");
    fs::remove_file(&f.0).unwrap();
    assert_eq!(f.query("script", true, None, 1), empty("unread"));
    assert_eq!(
        f.query("script", false, None, 2),
        "{\"status\":\"resource\",\"sites\":[]}\n"
    );
    fs::create_dir(&f.0).unwrap();
    assert_eq!(f.query("module", true, None, 2), empty("resource"));
    fs::remove_dir(&f.0).unwrap();
}

#[test]
fn query_path_is_an_os_string() {
    use std::os::unix::ffi::OsStrExt;
    let mut f = Fixture::new(b"");
    let other =
        f.0.with_file_name(std::ffi::OsStr::from_bytes(b"input-\xff.js"));
    fs::rename(&f.0, &other).unwrap();
    f.0 = other;
    assert_eq!(f.query("module", true, None, 0), empty("parsed"));
}

#[test]
fn instance_reference_budget_is_shared() {
    let prefix = "const e=require('electron');const w=new e.BrowserWindow({});";
    let src = format!("{prefix}{}", "w.loadURL(url);".repeat(1023));
    let out = Fixture::new(src.as_bytes()).query("script", true, None, 0);
    assert_eq!(out.matches(r#""kind":"loadURL""#).count(), 1023);
    for extra in ["w;", "e.app.quit();"] {
        let input = Fixture::new(format!("{src}{extra}").as_bytes());
        assert_eq!(input.query("script", true, None, 2), empty("resource"));
    }
}

#[test]
fn window_instance_links_are_lexical() {
    let js = "/*π*/const e=require('electron');const w=new e.BrowserWindow({});pass(w);function nested(){w.loadURL(url)}function shadow(w){w.loadURL(fake)}w.webContents.on('will-attach-webview',(e,p)=>{});";
    let out = Fixture::new(js.as_bytes()).query("script", true, None, 0);
    let span = |s: &str| {
        let i = js.find(s).unwrap();
        format!("[{},{}]", i, i + s.len())
    };
    let receiver = |s: &str| {
        let i = js.find(s).unwrap();
        format!("[{},{}]", i, i + 1)
    };
    let expected = format!(
        r#","instance":{{"declaration_span":{},"binding_span":{},"references":[{{"receiver_span":{},"kind":"escape","call_span":null,"arguments":[]}},{{"receiver_span":{},"kind":"loadURL","call_span":{},"arguments":[{}]}},{{"receiver_span":{},"kind":"will-attach-webview","call_span":{},"arguments":[{},{}]}}]}}}}"#,
        span("w=new e.BrowserWindow({})"),
        receiver("w=new"),
        receiver("w);"),
        receiver("w.loadURL(url)"),
        span("w.loadURL(url)"),
        span("url"),
        receiver("w.webContents"),
        span("w.webContents.on('will-attach-webview',(e,p)=>{})"),
        span("'will-attach-webview'"),
        span("(e,p)=>{}")
    );
    assert!(out.contains(&expected), "{out}");
}

#[test]
fn instance_guards_and_alternatives() {
    let run = |tail: &str| {
        let code =
            format!("import {{BrowserWindow as B}} from 'electron';const w=new B(opts);{tail}");
        Fixture::new(code.as_bytes()).query("module", true, None, 0)
    };
    let out = run(r#"if(x) w.loadURL(a); else w.loadURL(`b${q}`);
        w.webContents.on("will-attach-webview", function(){});
        w.webContents.on('will-attach-webview', ()=>{});
        {const w=new B({}); w.loadURL(z)}"#);
    assert_eq!(out.matches(r#""instance":"#).count(), 2);
    assert_eq!(out.matches(r#""kind":"loadURL""#).count(), 3);
    assert_eq!(out.matches(r#""kind":"will-attach-webview""#).count(), 2);
    let out = run(
        r#"w?.loadURL(a);w.loadURL?.(a);w['loadURL'](u);w.loadURL(...a);
        w.webContents.on('will-attach-webview', cb); w.webContents.on(name,()=>{});
        w.webContents.on('will-attach-web\u0076iew',()=>{}); w.loadURL(a,b);
        w.webContents['on']('will-attach-webview',()=>{}); w.lo\u0061dURL(a);"#,
    );
    assert_eq!(out.matches(r#""kind":"unresolved""#).count(), 10, "{out}");
    for write in [
        "w=x",
        "({key:w.id}=obj)",
        "w.webContents.on=x",
        "delete w[key]",
        "[w.loadURL]=x",
        "w.loadURL++",
        "for(w.x of xs){}",
    ] {
        let out = run(&format!("w.loadURL(a); {write}"));
        assert_eq!(out.matches(r#""kind":"unresolved""#).count(), 2, "{out}");
    }
    let out = run("let x; ({[w.id]:x}=obj); w.loadURL(url)");
    assert_eq!(out.matches(r#""kind":"loadURL""#).count(), 1, "{out}");
    let out = run(r#"w.loadURL(w.loadURL(x)); \u0077.loadURL(url); export { w };"#);
    assert_eq!(out.matches(r#""kind":"loadURL""#).count(), 2, "{out}");
    assert_eq!(out.matches(r#""kind":"unresolved""#).count(), 1, "{out}");
    assert_eq!(out.matches(r#""kind":"escape""#).count(), 1, "{out}");
    let out = run("eval(s);w.loadURL(a)");
    assert!(!out.contains(r#""instance":"#));
}

#[test]
fn instance_requires_direct_single_lexical_binding() {
    for code in [
        "var w=new e.BrowserWindow({})",
        "let w; w=new e.BrowserWindow({})",
        "let w=null; w=new e.BrowserWindow({})",
        "this.w=new e.BrowserWindow({})",
        "let {w}=new e.BrowserWindow({})",
        "let [w]=new e.BrowserWindow({})",
        "let w=new e.BrowserWindow({}), v=0",
        "let v=0, w=new e.BrowserWindow({})",
        "const w=wrap(new e.BrowserWindow({}))",
        "const w=new e.Other({})",
        "const w=new e.BrowserWindow({}), v=0",
        "const {w}=new e.BrowserWindow({})",
        "const w=(new e.BrowserWindow({}))",
    ] {
        let src = format!("const e=require('electron');{code};w.loadURL(x)");
        let out = Fixture::new(src.as_bytes()).query("script", true, None, 0);
        assert!(!out.contains(r#""instance":"#), "{out}");
    }
    let out = Fixture::new(
        b"const e=require('electron'); w.loadURL(x); const w=new e.BrowserWindow();w.loadURL(y);",
    )
    .query("script", true, None, 0);
    assert_eq!(out.matches(r#""kind":"unresolved""#).count(), 1);
    assert_eq!(out.matches(r#""kind":"loadURL""#).count(), 1);
}

#[test]
fn lexical_let_preserves_wire_and_write_veto() {
    let run = |keyword: &str, before: &str, after: &str| {
        let src = format!(
            "import {{BrowserWindow as B}} from 'electron';{before}{keyword} w=new B(options);{after}"
        );
        Fixture::new(src.as_bytes()).query("module", true, None, 0)
    };
    let calls = "w.loadURL(url);w.webContents.on('will-attach-webview',()=>{});";
    let tail = format!("registry.push(w);function other(w){{w=x}}{calls}");
    // Pad the keyword so that even raw byte offsets must be identical.
    let out = run("let  ", "", &tail);
    assert_eq!(out, run("const", "", &tail));
    for kind in ["escape", "loadURL", "will-attach-webview"] {
        assert!(out.contains(&format!(r#""kind":"{kind}""#)), "{out}");
    }
    let out = run("let", "w.loadURL(early);", calls);
    assert_eq!(out.matches(r#""kind":"unresolved""#).count(), 1);
    assert_eq!(out.matches(r#""kind":"loadURL""#).count(), 1);
    for write in [
        "w=x;",
        "w.loadURL=x;",
        "delete w.webContents.on;",
        "[w]=xs;",
    ] {
        for tail in [format!("{write}{calls}"), format!("{calls}{write}")] {
            let out = run("let", "", &tail);
            assert_eq!(out.matches(r#""kind":"unresolved""#).count(), 3, "{out}");
            assert!(!out.contains(r#""kind":"loadURL""#));
            assert!(!out.contains(r#""kind":"will-attach-webview""#));
        }
    }
}

#[test]
fn escaped_app_retains_only_callback_syntax() {
    let src = "/*π*/import {app as a} from 'electron';pass({a});a.on('web-contents-created',(ev,c)=>{pass(c);c.on('other',fn);function shadow(c){c.on('will-attach-webview',()=>{})}function nested(){c.on('will-attach-webview',(e,p)=>{})}})";
    let out = Fixture::new(src.as_bytes()).query("module", true, None, 0);
    let pos = |token: &str, len: usize| {
        let i = src.find(token).unwrap();
        format!("[{},{}]", i, i + len)
    };
    let call = "c.on('will-attach-webview',(e,p)=>{})";
    let event = "'will-attach-webview'";
    let listener = "(e,p)=>{}";
    let expected = format!(
        r#""reason":"namespace_escape","owner":null,"member":null,"owner_span":null,"member_span":null,"web_contents_created":{{"first_parameter_span":{},"binding_span":{},"references":[{{"receiver_span":{},"kind":"escape","call_span":null,"arguments":[]}},{{"receiver_span":{},"kind":"unresolved","call_span":null,"arguments":[]}},{{"receiver_span":{},"kind":"will-attach-webview","call_span":{},"arguments":[{},{}]}}]}}"#,
        pos("ev,c", 2),
        pos("c)=>", 1),
        pos("c);", 1),
        pos("c.on('other'", 1),
        pos(call, 1),
        pos(call, call.len()),
        pos("'will-attach-webview',(e,p)", event.len()),
        pos(listener, listener.len())
    );
    assert!(out.contains(&expected), "{out}");
}

#[test]
fn callback_symbol_writes_and_unsupported_receivers() {
    let run = |body: &str| {
        let s = format!(
            r#"const e=require("electron");e.app.on("web-contents-created",function(ev,c){{{body}}})"#
        );
        Fixture::new(s.as_bytes()).query("script", true, None, 0)
    };
    let call = "c.on('will-attach-webview',function(){});";
    let out = run(&format!("{call}{call}"));
    assert_eq!(
        out.matches(r#""kind":"will-attach-webview""#).count(),
        2,
        "{out}"
    );
    for write in ["c=x;", "c.on=x;", "[c]=x;", "delete c[key];", "var c=x;"] {
        for body in [format!("{write}{call}"), format!("{call}{write}")] {
            let out = run(&body);
            assert!(out.contains(r#""kind":"unresolved""#), "{body}: {out}");
            assert!(
                !out.contains(r#""kind":"will-attach-webview""#),
                "{body}: {out}"
            );
        }
    }
    let out = run(
        r#"c?.on('will-attach-webview',()=>{});c.on?.('will-attach-webview',()=>{});c['on']('will-attach-webview',()=>{});c.on('will-attach-webview',fn);c.on(name,()=>{});c.webContents.on('will-attach-webview',()=>{});c.loadURL(url);\u0063.on('will-attach-webview',()=>{});"#,
    );
    assert_eq!(out.matches(r#""kind":"unresolved""#).count(), 8, "{out}");
}

#[test]
fn callback_requires_exact_outer_site() {
    for (mode, prefix, receiver) in [
        ("module", "import {app} from 'electron';", "app"),
        ("script", "const ns=require('electron');", "ns.app"),
    ] {
        let src = format!(
            "{prefix} class C {{ #x; f(){{ {receiver}.on.#x=y }} }} {receiver}.on('web-contents-created',(ev,c)=>{{}})"
        );
        let out = Fixture::new(src.as_bytes()).query(mode, true, None, 0);
        assert!(!out.contains(r#""web_contents_created":"#), "{out}");
    }
    let read = Fixture::new(b"import {app} from 'electron';pass(app);let x;({[app.name]:x}=obj);app.on('web-contents-created',(ev,c)=>{})");
    assert!(
        read.query("module", true, None, 0)
            .contains(r#""web_contents_created":"#)
    );
    for tail in [
        "app.on('web-contents-created',cb)",
        "app.on('web-contents-created', (ev)=>{})",
        "app.on('web-contents-created',(ev,...c)=>{})",
        "app.on('web-contents-created',(ev,{c})=>{})",
        "app.on('web-contents-created',(ev,c=x)=>{})",
        "app.on('web-contents-created',(ev,c)=>{},extra)",
        "app.on('other',(ev,c)=>{})",
        "app.once('web-contents-created',(ev,c)=>{})",
        "app?.on('web-contents-created',(ev,c)=>{})",
        "app.on?.('web-contents-created',(ev,c)=>{})",
        "app['on']('web-contents-created',(ev,c)=>{})",
        "function f(app){app.on('web-contents-created',(ev,c)=>{})}",
        "eval(x);app.on('web-contents-created',(ev,c)=>{})",
        "app.on('web-contents-created',(ev,c)=>{});app.on=x",
        "class C { #x; f(){ app.#x=y } } app.on('web-contents-created',(ev,c)=>{})",
        "other.on=x;app.on('web-contents-created',(ev,c)=>{})",
        r#"app.on('web-contents-cre\u0061ted',(ev,c)=>{})"#,
        r#"app.on('web-contents-created',(ev,\u0063)=>{})"#,
        r#"\u0061pp.on('web-contents-created',(ev,c)=>{})"#,
    ] {
        let s = format!("import {{app,app as other}} from 'electron';pass(app);{tail}");
        let out = Fixture::new(s.as_bytes()).query("module", true, None, 0);
        assert!(!out.contains(r#""web_contents_created":"#), "{tail}: {out}");
    }
}

#[test]
fn callback_and_instance_share_one_budget() {
    let src = format!(
        "const e=require('electron');const w=new e.BrowserWindow();w.loadURL(u);e.app.on('web-contents-created',(ev,c)=>{{{}}});",
        "pass(c);".repeat(1021)
    );
    let out = Fixture::new(src.as_bytes()).query("script", true, None, 0);
    assert_eq!(out.matches(r#""kind":"escape""#).count(), 1021);
    for extra in ["w;", "e.app.quit();"] {
        let input = Fixture::new(format!("{src}{extra}").as_bytes());
        assert_eq!(input.query("script", true, None, 2), empty("resource"));
    }
    let more = src.replace("pass(c);", "pass(c,c);");
    assert_eq!(
        Fixture::new(more.as_bytes()).query("script", true, None, 2),
        empty("resource")
    );
}

#[test]
fn callback_first_parameter_includes_pattern_and_default() {
    for first in ["evt", "{a,b}", "[a,b] = pair", "evt = f(1,2)", "{a,b} = {}"] {
        let prefix = "import {app} from 'electron';app.on('web-contents-created',(/*π*/";
        let src = format!("{prefix}{first} /* after */, /* before */ contents)=>{{}})");
        let out = Fixture::new(src.as_bytes()).query("module", true, None, 0);
        let b = src.find("contents)").unwrap();
        let expected = format!(
            r#""web_contents_created":{{"first_parameter_span":[{},{}],"binding_span":[{},{}],"references":[]}}"#,
            prefix.len(),
            prefix.len() + first.len(),
            b,
            b + 8
        );
        assert!(out.contains(&expected), "{out}");
    }
}

fn attach_source(callback: bool, listener: &str) -> String {
    if callback {
        format!(
            "/*π*/import {{app}} from 'electron';pass(app);app.on('web-contents-created',(event,c)=>{{c.on('will-attach-webview',{listener})}})"
        )
    } else {
        format!(
            "/*π*/import {{BrowserWindow as B}} from 'electron';const w=new B(opts);w.webContents.on('will-attach-webview',{listener})"
        )
    }
}

#[test]
fn rejection_spans_link_only_the_inner_event() {
    for callback in [false, true] {
        for header in [
            "evt =>",
            "(evt,p,q) =>",
            "function(evt)",
            "function named(evt,p,q)",
        ] {
            for conditional in [false, true] {
                let call = "evt /*π*/ .preventDefault( /* empty */ )";
                let test = "!allowed({partition:q.partition})";
                let body = if conditional {
                    format!("{{ if ({test}) {{ {call}; return; }} p.preload=opaque() }}")
                } else {
                    format!("{{\n{call}\n}}")
                };
                let src = attach_source(callback, &format!("{header} {body}"));
                let out = Fixture::new(src.as_bytes()).query("module", true, None, 0);
                let span = |i: usize, n: usize| format!("[{},{}]", i, i + n);
                let at = |token: &str| span(src.find(token).unwrap(), token.len());
                let expected = format!(
                    r#","rejection":{{"binding_span":{},"receiver_span":{},"call_span":{},"condition_span":{},"return_span":{},"body_span":{}}}"#,
                    at("evt"),
                    span(src.find(call).unwrap(), 3),
                    at(call),
                    if conditional { at(test) } else { "null".into() },
                    if conditional {
                        at("return;")
                    } else {
                        "null".into()
                    },
                    at(&body)
                );
                assert!(out.contains(&expected), "{out} expected {expected}");
                assert_eq!(out.matches(r#""rejection":"#).count(), 1);
                if callback {
                    assert!(out.contains(r#""reason":"namespace_escape","owner":null"#));
                }
            }
        }
    }
}

#[test]
fn unsupported_rejection_keeps_attach_reference() {
    for listener in [
        "e=>e.preventDefault()",
        "async e=>{e.preventDefault()}",
        "function*(e){e.preventDefault()}",
        "function e(e){e.preventDefault()}",
        "({e})=>{e.preventDefault()}",
        "(e=x)=>{e.preventDefault()}",
        "(...e)=>{e.preventDefault()}",
        "(e,{p})=>{e.preventDefault()}",
        "(e,p=1)=>{e.preventDefault()}",
        "e=>{event.preventDefault()}",
        "e=>{e.preventDefault(1)}",
        "e=>{e['preventDefault']()}",
        "e=>{e?.preventDefault()}",
        "e=>{e.preventDefault?.()}",
        r#"e=>{e.preventDef\u0061ult()}"#,
        r#"e=>{\u0065.preventDefault()}"#,
        r#"\u0065=>{e.preventDefault()}"#,
        r#"function n\u0061me(e){e.preventDefault()}"#,
        "e=>{e.preventDefault();e.preventDefault()}",
        "e=>{e.preventDefault();x()}",
        "e=>{'use strict';e.preventDefault()}",
        "e=>{setTimeout(()=>e.preventDefault())}",
        "e=>{const a=e;a.preventDefault()}",
        "e=>{try{e.preventDefault()}finally{}}",
        "e=>{if(x){e.preventDefault()}}",
        "e=>{if(x){e.preventDefault();return 1}}",
        "e=>{if(x){e.preventDefault();return}else{}}",
        "e=>{if(x){e.preventDefault();return}pass(e)}",
        "e=>{if(x){e.preventDefault();return}e.preventDefault=f}",
        "e=>{if(x){e.preventDefault();return}e=x}",
        "e=>{if(x){e.preventDefault();return}function nested(){pass(e)}}",
        "e=>{if(pass(e)){e.preventDefault();return}}",
        "e=>{if(x){let e=f;e.preventDefault();return}}",
        "e=>{if(x){e.preventDefault();return}var e=f}",
    ] {
        for callback in [false, true] {
            let src = attach_source(callback, listener);
            let out = Fixture::new(src.as_bytes()).query("module", true, None, 0);
            assert!(
                out.contains(r#""kind":"will-attach-webview""#),
                "{listener}: {out}"
            );
            assert!(!out.contains(r#""rejection":"#), "{listener}: {out}");
        }
    }
}

#[test]
fn rejection_respects_receiver_hazards_and_budget() {
    let prefix = "const ns=require('electron');const w=new ns.BrowserWindow();";
    let stmt = "w.webContents.on('will-attach-webview',e=>{e.preventDefault()});";
    let hazard = format!("{prefix}{stmt}w.webContents.on=x;");
    let out = Fixture::new(hazard.as_bytes()).query("script", true, None, 0);
    assert!(out.contains(r#""kind":"unresolved""#));
    assert!(!out.contains(r#""rejection":"#));
    let src = format!("{prefix}{}", stmt.repeat(1023));
    let out = Fixture::new(src.as_bytes()).query("script", true, None, 0);
    assert_eq!(out.matches(r#""rejection":"#).count(), 1023);
    let more = Fixture::new(format!("{src}{stmt}").as_bytes());
    assert_eq!(more.query("script", true, None, 2), empty("resource"));
}

#[test]
fn guest_operations_are_ordered_and_symbol_bound() {
    let guard = "if (!(0,allow)({src:q.src,partition:q.partition,check:x=>ok(x)})) {e.preventDefault();return;}";
    let middle = "if (q.partition) { (0,install)(ns.fromPartition(q.partition)); }";
    let tail = "p.nodeIntegration=false; p.nodeIntegration=true; delete p.preload; delete q.preload; delete p.preloadURL; delete q.preloadURL; p.preload = /*a*/ makePath() /*b*/;";
    for callback in [true, false] {
        let src = attach_source(callback, &format!("(e,p,q)=>{{{guard}{middle}{tail}}}"));
        let out = Fixture::new(src.as_bytes()).query("module", true, None, 0);
        let at = |s: &str| {
            let i = src.find(s).unwrap();
            format!("[{},{}]", i, i + s.len())
        };
        let p = src.find("p,q)").unwrap();
        let prefix = format!(
            r#","guest_writes":{{"preferences_binding_span":[{},{}],"params_binding_span":[{},{}],"intervening_span":{},"items":["#,
            p,
            p + 1,
            p + 2,
            p + 3,
            at(middle)
        );
        assert!(out.contains(&prefix), "{out}");
        let mut suffix = out.split_once(&prefix).unwrap().1;
        for (stmt, target, action) in [
            ("p.nodeIntegration=false;", "preferences", "assign"),
            ("p.nodeIntegration=true;", "preferences", "assign"),
            ("delete p.preload;", "preferences", "delete"),
            ("delete q.preload;", "params", "delete"),
            ("delete p.preloadURL;", "preferences", "delete"),
            ("delete q.preloadURL;", "params", "delete"),
            (
                "p.preload = /*a*/ makePath() /*b*/;",
                "preferences",
                "assign",
            ),
        ] {
            let part = format!(r#""target":"{target}","op":"{action}","span":{}"#, at(stmt));
            suffix = suffix
                .split_once(&part)
                .unwrap_or_else(|| panic!("{part}: {suffix}"))
                .1;
        }
        assert_eq!(out.matches(r#""value_kind":"boolean""#).count(), 2);
        assert_eq!(
            out.matches(r#""value_kind":null,"value_span":null"#)
                .count(),
            4
        );
        assert!(suffix.contains(&format!(
            r#""value_kind":"dynamic","value_span":{}"#,
            at("makePath()")
        )));
    }
}

#[test]
fn guest_writes_keep_raw_rhs_and_no_intervening_statement() {
    let src = attach_source(
        false,
        "function hook(e,options,attrs){if(x){e.preventDefault();return} options.π = /*π*/ (true) /*x*/; delete attrs.preload}",
    );
    let out = Fixture::new(src.as_bytes()).query("module", true, None, 0);
    let span = |s: &str| {
        let i = src.find(s).unwrap();
        format!("[{},{}]", i, i + s.len())
    };
    let key = src.find("π =").unwrap();
    let receiver = src.find("options.").unwrap();
    let expected = format!(
        r#""intervening_span":null,"items":[{{"target":"preferences","op":"assign","span":{},"receiver_span":[{},{}],"key_span":[{},{}],"value_kind":"dynamic","value_span":{}}},{{"target":"params","op":"delete","span":{}"#,
        span("options.π = /*π*/ (true) /*x*/;"),
        receiver,
        receiver + 7,
        key,
        key + 2,
        span("(true)"),
        span("delete attrs.preload")
    );
    assert!(out.contains(&expected), "{out} expected {expected}");
}

#[test]
fn ambiguous_guest_operations_keep_rejection() {
    for tail in [
        "",
        "if(x) p.a=true;",
        "if(x) p.a=true; p.b=true;",
        "if(x){} if(y){} p.a=true;",
        "if(x){pass(p)} p.a=true;",
        "if(x){pass(q)} p.a=true;",
        "if(x){q.a=x} p.a=true;",
        "if(x){pass(()=>q.a)} p.a=true;",
        "p.a=x; trace(); p.b=y;",
        "p.a=x; return;",
        "let a=p;a.key=x;",
        "p.a=q.a;",
        "p.a=()=>p;",
        "p.a=(q.b=x);",
        "p.a=p.b=x;",
        "p.a+=1;",
        "p.a++;",
        "p[x]=true;",
        "delete p['a'];",
        "delete p?.x;",
        "p=x;",
        "q=x;",
        "p.a.b=true;",
        "other.a=false;",
        r#"p.\u0061=true;"#,
        "if(x){var p=y} p.a=true;",
        "if(x){q.fn()} p.x=true;",
    ] {
        let src = attach_source(
            false,
            &format!("(e,p,q)=>{{if(x){{e.preventDefault();return}}{tail}}}"),
        );
        let out = Fixture::new(src.as_bytes()).query("module", true, None, 0);
        assert!(out.contains(r#""rejection":"#), "{tail}: {out}");
        assert!(!out.contains(r#""guest_writes":"#), "{tail}: {out}");
    }
    for header in ["(e,p,q,x)", "(e,p)"] {
        let src = attach_source(
            true,
            &format!("{header}=>{{if(x){{e.preventDefault();return}}p.a=true}}"),
        );
        let out = Fixture::new(src.as_bytes()).query("module", true, None, 0);
        assert!(out.contains(r#""rejection":"#));
        assert!(!out.contains(r#""guest_writes":"#));
    }
}

#[test]
fn guest_items_share_the_site_and_reference_limit() {
    for n in [1022, 1023] {
        let src = attach_source(
            false,
            &format!(
                "(e,p,q)=>{{if(x){{e.preventDefault();return}}{}}}",
                "p.x=true;".repeat(n)
            ),
        );
        let f = Fixture::new(src.as_bytes());
        if n == 1022 {
            assert_eq!(
                f.query("module", true, None, 0)
                    .matches(r#""target":"preferences""#)
                    .count(),
                1022
            );
        } else {
            assert_eq!(f.query("module", true, None, 2), empty("resource"));
        }
    }
}

#[test]
fn guest_arguments_handoff_is_not_a_plain_parameter_use() {
    let script=b"const ns=require('electron');const w=new ns.BrowserWindow();w.webContents.on('will-attach-webview',function(e,p,q){if(x){e.preventDefault();return}if(y){var arguments;pass(arguments[1])}p.x=true})";
    let out = Fixture::new(script).query("script", true, None, 0);
    assert!(out.contains(r#""rejection":"#), "{out}");
    assert!(!out.contains(r#""guest_writes":"#), "{out}");
    for test in [
        "pass(arguments[1])",
        "pass(()=>arguments[2])",
        r#"pass(argum\u0065nts[1])"#,
    ] {
        let src = attach_source(
            false,
            &format!("function(e,p,q){{if({test}){{e.preventDefault();return}}p.x=true}}"),
        );
        let out = Fixture::new(src.as_bytes()).query("module", true, None, 0);
        assert!(out.contains(r#""rejection":"#), "{out}");
        assert!(!out.contains(r#""guest_writes":"#), "{out}");
    }
    let src = attach_source(
        false,
        "function(e,p,q){if(ok?q.src:other){e.preventDefault();return}p.x=true}",
    );
    let src = format!("{src};function elsewhere(){{pass(arguments[1])}}");
    let out = Fixture::new(src.as_bytes()).query("module", true, None, 0);
    assert!(out.contains(r#""guest_writes":"#), "{out}");
}

#[test]
fn preload_spelling_spans() {
    let decl = r#"function getPreloadPath() { return node_path_1.default.join(__dirname, "preload.js"); }"#;
    let call = "getPreloadPath()";
    let src = format!(
        "/*π*/const e=require('electron'); {decl} new e.BrowserWindow({{webPreferences:{{preload:{call}}}}})"
    );
    let out = Fixture::new(src.as_bytes()).query("script", true, None, 0);
    let at = |s: &str| {
        let i = src.find(s).unwrap();
        format!("[{},{}]", i, i + s.len())
    };
    let start = src.find(call).unwrap();
    let last = src.rfind(call).unwrap();
    let expected = format!(
        r#""value_kind":"dynamic","value_span":{},"web_preferences":null,"preload_expression":{{"kind":"helper_join","dirname_span":{},"component_span":{},"callee_span":[{},{}],"declaration_span":{},"binding_span":[{},{}],"return_span":{},"join_span":{}}}"#,
        format_args!("[{},{}]", last, last + call.len()),
        at("__dirname"),
        at("preload.js"),
        last,
        last + call.len() - 2,
        at(decl),
        start,
        start + call.len() - 2,
        at(r#"return node_path_1.default.join(__dirname, "preload.js");"#),
        at(r#"node_path_1.default.join(__dirname, "preload.js")"#)
    );
    assert!(out.contains(&expected), "{out}");
    let src = "import {BrowserWindow as W} from 'electron';new W({webPreferences:{preload:`${__dirname}/electron-preload.js`}})";
    let out = Fixture::new(src.as_bytes()).query("module", true, None, 0);
    let d = src.find("__dirname").unwrap();
    let f = src.find("electron-preload.js").unwrap();
    assert!(out.contains(&format!(
        r#""preload_expression":{{"kind":"dirname_template","dirname_span":[{},{}],"component_span":[{},{}]}}"#,
        d, d+9, f, f+19)), "{out}");
}

fn preload_query(decl: &str, value: &str) -> String {
    let src = format!(
        "const e=require('electron');{decl}\nnew e.BrowserWindow({{webPreferences:{{preload:{value}}}}});"
    );
    let out = Fixture::new(src.as_bytes()).query("script", true, None, 0);
    let start = src.rfind(value).unwrap();
    assert!(out.contains(r#""key":"preload""#), "{out}");
    assert!(
        out.contains(&format!(
            r#""value_kind":"dynamic","value_span":[{},{}]"#,
            start,
            start + value.len()
        )),
        "{out}"
    );
    out
}

#[test]
fn preload_helper_guards() {
    let decl = "function f(){return p.join(__dirname,'a.js')}";
    for bad in [
        "function f(){return p.join(__dirname,'a.js')} f=x;",
        "function f(){return p.join(__dirname,'a.js')} function g(){f=x}",
        "function f(){return p.join(__dirname,'a.js')} function f(){}",
        "const f=()=>p.join(__dirname,'a.js');",
        "async function f(){return p.join(__dirname,'a.js')}",
        "function* f(){return p.join(__dirname,'a.js')}",
        "function f(x){return p.join(__dirname,'a.js')}",
        "function f(...x){return p.join(__dirname,'a.js')}",
        "function f(){'use strict';return p.join(__dirname,'a.js')}",
        "function f(){side();return p.join(__dirname,'a.js')}",
        "function f(){return (p.join(__dirname,'a.js'))}",
        "function f(){return p['join'](__dirname,'a.js')}",
        "function f(){return p?.join(__dirname,'a.js')}",
        "function f(){return p.join?.(__dirname,'a.js')}",
        "function f(){return p().join(__dirname,'a.js')}",
        "function f(){return p.join((__dirname),'a.js')}",
        "function f(){return p.join(__dirname,'dir','a.js')}",
        "function f(){return p.join(__dirname,'../file')}",
        "function f(){return p.join(__dirname,'a\\x2ejs')}",
        "function f(){return p.jo\\u0069n(__dirname,'a.js')}",
        "function f(){return p.join(__dirname,file)}",
    ] {
        assert!(
            !preload_query(bad, "f()").contains("preload_expression"),
            "{bad}"
        );
    }
    for value in [
        "(f)()",
        "f?.()",
        "f(x)",
        "f(...[])",
        "(f())",
        "\\u0066()",
        "other.f()",
        "`${__dirname}/.`",
        "`${__dirname}/..`",
        "`${__dirname}/a/b`",
        "`${__dirname}/${x}`",
        "`${ __dirname}/file`",
        "`${__dirname}/a\\x2ejs`",
        "`${other}/a.js`",
        "`${__dirname}/π`",
        "`${__dirname}/`",
    ] {
        assert!(
            !preload_query(decl, value).contains("preload_expression"),
            "{value}"
        );
    }
    let src = format!(
        "const e=require('electron');{decl} function g(f){{new e.BrowserWindow({{webPreferences:{{preload:f()}}}})}}"
    );
    assert!(
        !Fixture::new(src.as_bytes())
            .query("script", true, None, 0)
            .contains("preload_expression")
    );
    let src = "const e=require('electron'); new e.BrowserWindow({preload:`${__dirname}/a`,webPreferences:{['preload']:`${__dirname}/a`,other:`${__dirname}/a`}})";
    assert!(
        !Fixture::new(src.as_bytes())
            .query("script", true, None, 0)
            .contains("preload_expression")
    );
    assert!(
        preload_query(
            "function f /*π*/ () { return /*ok*/ $p . _x.join ( __dirname , '@file-1.js', ) }",
            "f(/**/)"
        )
        .contains("helper_join")
    );
}

#[test]
fn preload_limits_only_omit_expression() {
    for n in [256, 257] {
        let value = format!("`${{__dirname}}/{}`", "x".repeat(n));
        let out = preload_query("", &value);
        assert_eq!(out.contains("dirname_template"), n == 256);
        assert!(out.contains(r#""value_kind":"dynamic""#));
    }
    let decl = "function f(){return p.join(__dirname,'file')}";
    for n in [4096, 4097] {
        let padded = decl.replace("return", &format!("{}return", " ".repeat(n - decl.len())));
        assert_eq!(
            preload_query(&padded, "f()").contains("helper_join"),
            n == 4096
        );
        let call = format!("f({})", " ".repeat(n - 3));
        assert_eq!(
            preload_query(decl, &call).contains("helper_join"),
            n == 4096
        );
    }
}

#[test]
fn preload_declaration_ambiguity() {
    let decl = "function f(){return p.join(__dirname,'a.js')}";
    let stmt = "new e.BrowserWindow({webPreferences:{preload:f()}});";
    for extra in [
        "var f;",
        "var f=other;",
        "if(ok){function f(){}}",
        "({f}=other);",
        "for(f of xs){}",
    ] {
        let src = format!("const e=require('electron');{decl}{stmt}{extra}");
        let out = Fixture::new(src.as_bytes()).query("script", true, None, 0);
        let at = src.find("preload:f()").unwrap() + "preload:".len();
        assert!(out.contains(r#""key":"preload""#));
        assert!(out.contains(&format!(
            r#""value_kind":"dynamic","value_span":[{},{}]"#,
            at,
            at + 3
        )));
        assert!(!out.contains("preload_expression"), "{extra}: {out}");
    }
    let src = format!("const e=require('electron');{decl}function inner(f){{f=x;{stmt}}}{stmt}");
    let out = Fixture::new(src.as_bytes()).query("script", true, None, 0);
    assert_eq!(out.matches("helper_join").count(), 1);
}

#[test]
fn assign_options_spans() {
    let init = "{webPreferences:{preload:`${__dirname}/electron-preload.js`}}";
    let call = format!("Object /*π*/ .assign({init}, opt,)");
    let decl = format!("options = {call}");
    let src = format!(
        "import {{BrowserWindow}} from 'electron';function createWindow(opt){{let {decl}; const a=options.width; options.x = a; send(options); new BrowserWindow(options)}}"
    );
    let out = Fixture::new(src.as_bytes()).query("module", true, None, 0);
    let range = |i: usize, n: usize| format!("[{},{}]", i, i + n);
    let at = |token: &str| range(src.find(token).unwrap(), token.len());
    let prefix = format!(
        r#""options":null,"assign_options":{{"declaration_span":{},"binding_span":{},"argument_span":{},"call_span":{},"callee_span":{},"initial":{{"span":{},"#,
        at(&decl),
        at("options"),
        range(src.rfind("options").unwrap(), 7),
        at(&call),
        at("Object /*π*/ .assign"),
        at(init)
    );
    assert!(out.contains(&prefix), "{out}");
    let refs = format!(
        r#""source_span":{},"references":[{{"kind":"read","receiver_span":{},"key":"width","key_span":{},"span":{}}},{{"kind":"assign","receiver_span":{},"key":"x","key_span":{},"span":{}}},{{"kind":"other","receiver_span":{},"key":null,"key_span":null,"span":{}}}]}}"#,
        range(src.find(", opt,").unwrap() + 2, 3),
        range(src.find("options.width").unwrap(), 7),
        at("width"),
        at("options.width"),
        range(src.find("options.x").unwrap(), 7),
        range(src.find(".x").unwrap() + 1, 1),
        at("options.x = a"),
        range(src.find("options);").unwrap(), 7),
        range(src.find("options);").unwrap(), 7)
    );
    assert!(out.contains(&refs), "{out}");
    assert!(out.contains(r#""preload_expression":{"kind":"dirname_template""#));
}

fn assign_query(body: &str, code: i32) -> String {
    let src = format!("const e=require('electron');{body}");
    Fixture::new(src.as_bytes()).query("script", true, None, code)
}

#[test]
fn assign_options_guards() {
    let decl = "let o=Object.assign({},opt);";
    let ctor = "new e.BrowserWindow(o);";
    for init in [
        "var o=Object.assign({},opt);",
        "let o=Object.assign({},opt),b=0;",
        "let o;o=Object.assign({},opt);",
        "const {o}=Object.assign({},opt);",
        "let o=(Object.assign({},opt));",
        "let o=Object.assign({},opt,third);",
        "let o=Object.assign({},...opt);",
        "let o=Object.assign({},o);",
        "let o=Object.assign({o},opt);",
        "let o=Object.assign({},obj.opt);",
        "let o=Object.assign({},(opt));",
        "let o=Object.assign(base,opt);",
        "let o=Object?.assign({},opt);",
        "let o=Object.assign?.({},opt);",
        "let o=Object['assign']({},opt);",
        "let o=Object.a\\u0073sign({},opt);",
        "let o=global.Object.assign({},opt);",
        "let o=Object.assign({},\\u0061);",
        "let \\u006f=Object.assign({},opt);",
        "const Object=other;let o=Object.assign({},opt);",
        "let o=Object.assign({},opt);eval('');",
        "let o=Object.assign({},opt);o=update();",
    ] {
        let out = assign_query(&format!("{init}{ctor}"), 0);
        assert!(
            out.contains(r#""options":null"#) && !out.contains("assign_options"),
            "{init} {out}"
        );
    }
    for body in [
        format!("{decl}{ctor}o=next;"),
        format!("{decl}{ctor}function later(){{[o]=xs}}"),
        format!("const o=Object.assign({{}},opt);{ctor}o++;"),
        format!("{decl}{{let o=other;{ctor}}}"),
        format!("function f(Object){{{decl}{ctor}}}"),
        format!("for(let o=Object.assign({{}},opt);ok;){{{ctor}}}"),
        format!("{ctor}{decl}"),
        format!("{decl}new e.BrowserWindow(\\u006f);"),
        format!("{decl}new e.BrowserWindow((o));"),
        format!("{decl}new e.BrowserWindow(o, second);"),
        format!("{decl}new e.Other(o);"),
    ] {
        let out = assign_query(&body, 0);
        assert!(!out.contains("assign_options"), "{body} {out}");
    }
    assert_eq!(
        assign_query(&format!("{decl}let o;{ctor}"), 1),
        empty("invalid")
    );
}

#[test]
fn assign_options_reference_shapes() {
    let body = r#"
        function path(){return p.join(__dirname,'file.js')}
        const o = Object.assign({webPreferences:{preload:path()}},opt);
        {let o; o.ignored=1;}
        o.x = o.y = o.width;
        if(o.show) {o.height = o.x;}
        call(o); o[foo]; o?.optional; o.x++; delete o.name; o.x+=1;
        o.nested.value = 1; o.method(); o.\u0078; \u006f.x; [o.x]=a;
        new e.BrowserWindow(o,);
        o.later=1;
    "#;
    let out = assign_query(body, 0);
    assert!(out.contains("helper_join"), "{out}");
    assert_eq!(out.matches(r#""kind":"assign""#).count(), 3, "{out}");
    assert_eq!(out.matches(r#""kind":"read""#).count(), 3, "{out}");
    assert_eq!(out.matches(r#""kind":"other""#).count(), 11, "{out}");
    assert!(!out.contains("ignored") && !out.contains("later"));
    for key in ["_", "$a0", &"x".repeat(256), &"x".repeat(257), "π"] {
        let out = assign_query(
            &format!("let o=Object.assign({{}},opt);o.{key};new e.BrowserWindow(o)"),
            0,
        );
        assert_eq!(
            out.contains(r#""kind":"read""#),
            key.len() <= 256 && key.is_ascii()
        );
    }
}

#[test]
fn assign_options_shared_budget() {
    for n in [1023, 1024] {
        let body = format!(
            "const o=Object.assign({{}},opt);{}new e.BrowserWindow(o)",
            "o.x;".repeat(n)
        );
        if n == 1023 {
            let out = assign_query(&body, 0);
            assert_eq!(out.matches(r#""kind":"read""#).count(), n);
        } else {
            assert_eq!(assign_query(&body, 2), empty("resource"));
        }
    }
    // Each previous constructor argument is an opaque reference in subsequent rows.
    let large = format!(
        "const o=Object.assign({{a:'{}'}}, opt);",
        "a".repeat(1 << 20)
    );
    let body = format!("{large}{}", "new e.BrowserWindow(o);".repeat(44));
    let out = assign_query(&body, 0);
    assert_eq!(out.matches("assign_options").count(), 44);
    assert_eq!(out.matches(r#""kind":"other""#).count(), 44 * 43 / 2);
    assert_eq!(
        assign_query(&format!("{body}new e.BrowserWindow(o);"), 2),
        empty("resource")
    );
}

#[test]
fn assign_options_reference_boundaries() {
    let out = assign_query(
        "let o=Object.assign({},opt);while(o.show){break} [o.width]; for(o.x of xs){} o.x=new e.BrowserWindow(o);",
        0,
    );
    assert_eq!(out.matches(r#""kind":"read""#).count(), 2, "{out}");
    assert_eq!(out.matches(r#""kind":"other""#).count(), 2, "{out}");
    assert!(!out.contains(r#""kind":"assign""#));
}
