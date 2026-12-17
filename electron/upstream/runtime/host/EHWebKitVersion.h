// The startup check that keeps a converted app from running on a WebKit older
// than the one it was converted against.
#ifndef EH_WEBKIT_VERSION_H
#define EH_WEBKIT_VERSION_H

#import <Foundation/Foundation.h>

// CFBundleVersion of the WebKit.framework this process loaded, or nil.
NSString *EHInstalledWebKitVersion(void);

// Orders two WebKit build numbers.
NSComparisonResult EHCompareWebKitVersions(NSString *left, NSString *right);

// The title and body of the alert, under keys "title" and "body", in the
// language the user prefers. `preferredLanguages` names the languages to choose
// among; nil means the user's own. `installed` may be nil.
NSDictionary *EHWebKitRequirementMessage(NSString *installed, NSString *required,
                                         NSArray *preferredLanguages);

// Shows the alert and terminates when the loaded WebKit is older than
// `required`; returns with the process untouched otherwise. `required` may be
// nil, which means the bundle names no requirement and nothing is checked.
void EHRequireWebKitVersion(NSString *required);

#endif
