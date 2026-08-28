#import "EHWebKitVersion.h"
#import "WebKitLegacy.h"

// The message is shown before any of the app's own code runs, so it cannot come
// from the app's own localizations; the languages this host can speak are
// carried in the host itself.
typedef struct {
    const char *language;
    const char *title;       // takes the required version
    const char *body;        // takes the installed version, then the required one
    const char *unknownBody; // for a WebKit whose version cannot be read; takes the required one
} EHLocalizedMessage;

static const EHLocalizedMessage kMessages[] = {
    { "en",
      "This application requires WebKit %@ or later.",
      "You have WebKit %1$@. To use this application, you must install WebKit %2$@ or later.",
      "The version of WebKit on this computer cannot be determined. To use this application, you must install WebKit %@ or later." },
    { "es",
      "Esta aplicación requiere WebKit %@ o posterior.",
      "Tiene WebKit %1$@. Para usar esta aplicación, debe instalar WebKit %2$@ o posterior.",
      "No se puede determinar la versión de WebKit de este ordenador. Para usar esta aplicación, debe instalar WebKit %@ o posterior." },
    { "fr",
      "Cette application nécessite WebKit %@ ou ultérieur.",
      "Vous avez WebKit %1$@. Pour utiliser cette application, vous devez installer WebKit %2$@ ou ultérieur.",
      "Impossible de déterminer la version de WebKit installée sur cet ordinateur. Pour utiliser cette application, vous devez installer WebKit %@ ou ultérieur." },
    { "de",
      "Diese Anwendung erfordert WebKit %@ oder neuer.",
      "Sie haben WebKit %1$@. Um diese Anwendung zu verwenden, müssen Sie WebKit %2$@ oder neuer installieren.",
      "Die WebKit-Version auf diesem Computer kann nicht ermittelt werden. Um diese Anwendung zu verwenden, müssen Sie WebKit %@ oder neuer installieren." },
    { "pt",
      "Este aplicativo requer o WebKit %@ ou posterior.",
      "Você tem o WebKit %1$@. Para usar este aplicativo, você precisa instalar o WebKit %2$@ ou posterior.",
      "Não foi possível determinar a versão do WebKit neste computador. Para usar este aplicativo, você precisa instalar o WebKit %@ ou posterior." },
    { "it",
      "Questa applicazione richiede WebKit %@ o successivo.",
      "Hai WebKit %1$@. Per usare questa applicazione, devi installare WebKit %2$@ o successivo.",
      "Impossibile determinare la versione di WebKit su questo computer. Per usare questa applicazione, devi installare WebKit %@ o successivo." },
    { "nl",
      "Deze applicatie vereist WebKit %@ of nieuwer.",
      "U hebt WebKit %1$@. Om deze applicatie te gebruiken, moet u WebKit %2$@ of nieuwer installeren.",
      "De WebKit-versie op deze computer kan niet worden bepaald. Om deze applicatie te gebruiken, moet u WebKit %@ of nieuwer installeren." },
    { "ru",
      "Для этого приложения требуется WebKit %@ или новее.",
      "У вас установлен WebKit %1$@. Чтобы использовать это приложение, необходимо установить WebKit %2$@ или новее.",
      "Не удалось определить версию WebKit на этом компьютере. Чтобы использовать это приложение, необходимо установить WebKit %@ или новее." },
    { "ja",
      "このアプリケーションには WebKit %@ 以降が必要です。",
      "お使いの WebKit は %1$@ です。このアプリケーションを使用するには、WebKit %2$@ 以降をインストールしてください。",
      "このコンピュータの WebKit のバージョンを特定できません。このアプリケーションを使用するには、WebKit %@ 以降をインストールしてください。" },
    { "ko",
      "이 응용 프로그램에는 WebKit %@ 이상이 필요합니다.",
      "현재 WebKit %1$@이(가) 설치되어 있습니다. 이 응용 프로그램을 사용하려면 WebKit %2$@ 이상을 설치해야 합니다.",
      "이 컴퓨터의 WebKit 버전을 확인할 수 없습니다. 이 응용 프로그램을 사용하려면 WebKit %@ 이상을 설치해야 합니다." },
    { "zh-Hans",
      "此应用程序需要 WebKit %@ 或更高版本。",
      "您安装的是 WebKit %1$@。要使用此应用程序，您必须安装 WebKit %2$@ 或更高版本。",
      "无法确定此电脑上的 WebKit 版本。要使用此应用程序，您必须安装 WebKit %@ 或更高版本。" },
    { "zh-Hant",
      "此應用程式需要 WebKit %@ 或更新版本。",
      "您安裝的是 WebKit %1$@。若要使用此應用程式，您必須安裝 WebKit %2$@ 或更新版本。",
      "無法判斷此電腦上的 WebKit 版本。若要使用此應用程式，您必須安裝 WebKit %@ 或更新版本。" },
};
static const NSUInteger kMessageCount = sizeof(kMessages) / sizeof(kMessages[0]);

static const EHLocalizedMessage *EHPreferredMessage(NSArray *preferredLanguages) {
    NSMutableArray *languages = [NSMutableArray array];
    for (NSUInteger i = 0; i < kMessageCount; i++)
        [languages addObject:[NSString stringWithUTF8String:kMessages[i].language]];
    NSArray *preferred = [NSBundle preferredLocalizationsFromArray:languages
                                                    forPreferences:preferredLanguages];
    NSString *chosen = [preferred count] ? preferred[0] : @"en";
    for (NSUInteger i = 0; i < kMessageCount; i++) {
        if ([chosen isEqualToString:[NSString stringWithUTF8String:kMessages[i].language]])
            return &kMessages[i];
    }
    return &kMessages[0];
}

// Trunk builds carry a trailing '+' that says "somewhere after this build".
// It is dropped so the number shown in the message is the one a person would
// go looking for, and so a release build of the same number is accepted.
static NSString *EHNormalizedVersion(NSString *version) {
    NSString *trimmed = [version stringByTrimmingCharactersInSet:
                            [NSCharacterSet whitespaceAndNewlineCharacterSet]];
    while ([trimmed hasSuffix:@"+"])
        trimmed = [trimmed substringToIndex:[trimmed length] - 1];
    return trimmed;
}

// WebKit's build numbers restarted at 600 after the 8536/9537 series, so
// comparing them as plain numbers would rank the WebKit this OS shipped with
// above every build that has succeeded it. Anything from 600 to 999 belongs to
// the current series and sorts above anything that does not.
static NSInteger EHVersionSeries(NSString *version) {
    NSInteger major = [[[version componentsSeparatedByString:@"."] firstObject] integerValue];
    return (major >= 600 && major <= 999) ? 1 : 0;
}

NSComparisonResult EHCompareWebKitVersions(NSString *left, NSString *right) {
    NSString *a = EHNormalizedVersion(left), *b = EHNormalizedVersion(right);
    NSInteger seriesA = EHVersionSeries(a), seriesB = EHVersionSeries(b);
    if (seriesA != seriesB) return seriesA < seriesB ? NSOrderedAscending : NSOrderedDescending;

    NSArray *partsA = [a componentsSeparatedByString:@"."];
    NSArray *partsB = [b componentsSeparatedByString:@"."];
    NSUInteger count = MAX([partsA count], [partsB count]);
    for (NSUInteger i = 0; i < count; i++) {
        NSInteger valueA = i < [partsA count] ? [partsA[i] integerValue] : 0;
        NSInteger valueB = i < [partsB count] ? [partsB[i] integerValue] : 0;
        if (valueA != valueB) return valueA < valueB ? NSOrderedAscending : NSOrderedDescending;
    }
    return NSOrderedSame;
}

NSString *EHInstalledWebKitVersion(void) {
    // The bundle the WebView class came out of is the WebKit actually in use,
    // wherever it was loaded from.
    NSBundle *webKit = [NSBundle bundleForClass:NSClassFromString(@"WebView")];
    NSString *version = [webKit objectForInfoDictionaryKey:@"CFBundleVersion"];
    if (![version length]) {
        NSString *plist = @"/System/Library/Frameworks/WebKit.framework/Resources/Info.plist";
        version = [[NSDictionary dictionaryWithContentsOfFile:plist] objectForKey:@"CFBundleVersion"];
    }
    return [version length] ? version : nil;
}

NSDictionary *EHWebKitRequirementMessage(NSString *installed, NSString *required,
                                         NSArray *preferredLanguages) {
    const EHLocalizedMessage *message = EHPreferredMessage(preferredLanguages);
    NSString *requiredText = EHNormalizedVersion(required);
    NSString *body = [installed length]
        ? [NSString stringWithFormat:[NSString stringWithUTF8String:message->body],
                                     EHNormalizedVersion(installed), requiredText]
        : [NSString stringWithFormat:[NSString stringWithUTF8String:message->unknownBody],
                                     requiredText];
    return @{
        @"title": [NSString stringWithFormat:
                      [NSString stringWithUTF8String:message->title], requiredText],
        @"body": body,
    };
}

void EHRequireWebKitVersion(NSString *required) {
    if (![required length]) return;
    NSString *installed = EHInstalledWebKitVersion();
    if (installed && EHCompareWebKitVersions(installed, required) != NSOrderedAscending) return;
    NSLog(@"[host] WebKit %@ is older than the required %@",
          installed ?: @"(unreadable)", EHNormalizedVersion(required));

    NSDictionary *message = EHWebKitRequirementMessage(installed, required, nil);
    NSAlert *alert = [[NSAlert alloc] init];
    [alert setAlertStyle:NSCriticalAlertStyle];
    [alert setMessageText:message[@"title"]];
    [alert setInformativeText:message[@"body"]];
    [NSApp activateIgnoringOtherApps:YES];
    [alert runModal];
    [alert release];
    exit(1);
}
