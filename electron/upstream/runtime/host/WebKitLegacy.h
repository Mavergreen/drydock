// Declarations for the WebKit1 (WebView) Objective-C API and the private
// WebPreferences SPI. The backported WebKit.framework ships without headers,
// so the interfaces this host uses are declared here.
#ifndef EH_WEBKIT_LEGACY_H
#define EH_WEBKIT_LEGACY_H

#import <Cocoa/Cocoa.h>

// JavaScriptCore ships without headers here; only the opaque context handle is needed.
typedef const struct OpaqueJSContext *JSContextRef;
typedef struct OpaqueJSContext *JSGlobalContextRef;

@class WebView, WebFrame, WebDataSource, WebPreferences, WebScriptObject;

@interface WebHistoryItem : NSObject
- (NSString *)URLString;
- (NSString *)title;
@end

@interface WebBackForwardList : NSObject
- (int)backListCount;
- (int)forwardListCount;
- (WebHistoryItem *)itemAtIndex:(int)index;
- (WebHistoryItem *)currentItem;
@end

@interface WebScriptObject : NSObject
- (id)evaluateWebScript:(NSString *)script;
- (id)callWebScriptMethod:(NSString *)name withArguments:(NSArray *)args;
- (void)setValue:(id)value forKey:(NSString *)key;
- (id)valueForKey:(NSString *)key;
@end

@interface WebFrameView : NSView
- (NSView *)documentView;
@end

@interface WebDataSource : NSObject
- (NSURLRequest *)request;
- (NSURLRequest *)initialRequest;
@end

@interface WebFrame : NSObject
- (void)loadRequest:(NSURLRequest *)request;
- (void)loadHTMLString:(NSString *)string baseURL:(NSURL *)URL;
- (void)stopLoading;
- (void)reload;
- (WebScriptObject *)windowObject;
- (NSView *)frameView;
- (JSGlobalContextRef)globalContext;
- (WebDataSource *)dataSource;
- (NSString *)name;
@end

@interface WebPreferences : NSObject
- (id)initWithIdentifier:(NSString *)identifier;
- (void)setJavaScriptEnabled:(BOOL)flag;
- (void)setJavaScriptCanOpenWindowsAutomatically:(BOOL)flag;
- (void)setPlugInsEnabled:(BOOL)flag;
- (void)setLocalStorageEnabled:(BOOL)flag;
- (void)setDatabasesEnabled:(BOOL)flag;
- (void)setOfflineWebApplicationCacheEnabled:(BOOL)flag;
- (void)setLocalStorageDatabasePath:(NSString *)path;
- (void)setAllowsAnimatedImages:(BOOL)flag;
- (void)setUsesPageCache:(BOOL)flag;
- (void)setDefaultFontSize:(int)size;
// Private (WebPrivate) SPI.
- (void)setDeveloperExtrasEnabled:(BOOL)flag;
- (void)setWebSecurityEnabled:(BOOL)flag;
- (void)setAllowUniversalAccessFromFileURLs:(BOOL)flag;
- (void)setAllowFileAccessFromFileURLs:(BOOL)flag;
- (void)setXSSAuditorEnabled:(BOOL)flag;
- (void)setEncryptedMediaAPIEnabled:(BOOL)flag;
- (void)setLegacyEncryptedMediaAPIEnabled:(BOOL)flag;
- (void)setMediaKeysStorageDirectory:(NSString *)path;
- (void)setMediaSourceEnabled:(BOOL)flag;
- (void)setAcceleratedCompositingEnabled:(BOOL)flag;
- (void)setWebGLEnabled:(BOOL)flag;
- (void)setFetchAPIEnabled:(BOOL)flag;
- (void)setServiceWorkersEnabled:(BOOL)flag;
- (void)setPeerConnectionEnabled:(BOOL)flag;
- (void)setMediaDevicesEnabled:(BOOL)flag;
- (BOOL)encryptedMediaAPIEnabled;
@end

@interface WebDownload : NSURLDownload
@end

@interface WebView : NSView
+ (BOOL)canShowMIMEType:(NSString *)mimeType;
- (id)initWithFrame:(NSRect)frame frameName:(NSString *)frameName groupName:(NSString *)groupName;
- (WebFrame *)mainFrame;
- (void)setFrameLoadDelegate:(id)delegate;
- (void)setUIDelegate:(id)delegate;
- (void)setPolicyDelegate:(id)delegate;
- (void)setResourceLoadDelegate:(id)delegate;
- (void)setDownloadDelegate:(id)delegate;
- (WebPreferences *)preferences;
- (void)setPreferences:(WebPreferences *)prefs;
- (void)setPreferencesIdentifier:(NSString *)identifier;
- (NSString *)stringByEvaluatingJavaScriptFromString:(NSString *)script;
- (WebScriptObject *)windowScriptObject;
- (void)setCustomUserAgent:(NSString *)userAgent;
- (NSString *)userAgentForURL:(NSURL *)url;
- (void)setDrawsBackground:(BOOL)flag;
- (void)setShouldUpdateWhileOffscreen:(BOOL)flag;
- (void)setGroupName:(NSString *)name;
- (void)setEditable:(BOOL)flag;
- (NSString *)mainFrameURL;
- (WebBackForwardList *)backForwardList;
- (void)goToBackForwardItem:(WebHistoryItem *)item;
- (void)setContinuousSpellCheckingEnabled:(BOOL)enabled;
// Dashboard region support: WebKit computes the regions a page declares with
// -webkit-dashboard-region and reports them to the UI delegate.
- (void)_setDashboardBehavior:(NSUInteger)behavior to:(BOOL)flag;
// The regions as they stand right now, rather than as last reported.
- (NSDictionary *)_dashboardRegions;
- (BOOL)isContinuousSpellCheckingEnabled;
- (BOOL)canGoBack;
- (BOOL)canGoForward;
- (BOOL)goBack;
- (BOOL)goForward;
- (void)setMainFrameURL:(NSString *)url;
- (BOOL)searchFor:(NSString *)string direction:(BOOL)forward caseSensitive:(BOOL)caseFlag wrap:(BOOL)wrapFlag;
- (void)setTextSizeMultiplier:(float)multiplier;
- (float)textSizeMultiplier;
- (void)setPageSizeMultiplier:(float)multiplier;
- (float)pageSizeMultiplier;
- (void)copy:(id)sender;
- (void)cut:(id)sender;
- (void)paste:(id)sender;
- (void)selectAll:(id)sender;
- (void)delete:(id)sender;
- (NSString *)mainFrameTitle;
- (void)setMaintainsBackForwardList:(BOOL)flag;
- (void)reload:(id)sender;
- (void)reloadFromOrigin:(id)sender;
- (NSString *)mainFrameTitle;
- (void)setMaintainsBackForwardList:(BOOL)flag;
+ (void)registerURLSchemeAsLocal:(NSString *)scheme;
@end

@protocol WebPolicyDecisionListener <NSObject>
- (void)use;
- (void)ignore;
- (void)download;
@end

@interface NSObject (EHWebScriptBridging)
+ (BOOL)isSelectorExcludedFromWebScript:(SEL)selector;
+ (BOOL)isKeyExcludedFromWebScript:(const char *)name;
+ (NSString *)webScriptNameForSelector:(SEL)selector;
@end

#endif
