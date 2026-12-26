// profil pentru testele de compositing: fără popup-uri, autoupdate activ

// actualizări automate
user_pref("app.update.auto", true);
user_pref("app.update.enabled", true);
user_pref("app.update.background", true);
user_pref("app.update.service.enabled", true);
user_pref("app.update.checkInstallTime", false);
user_pref("app.update.silent", true);
user_pref("app.update.staging.enabled", false);

// devtools: în tab, fără fereastră/popup separat
user_pref("devtools.chrome.enabled", false);
user_pref("devtools.debugger.remote-enabled", true);
user_pref("devtools.debugger.prompt-connection", false);
user_pref("devtools.debugger.force-local", true);
user_pref("devtools.errorconsole.enabled", false);
user_pref("devtools.console.stdout.content", true);
user_pref("devtools.toolbox.host", "window");
user_pref("devtools.toolbox.height", "480");
user_pref("devtools.toolbox.width", "800");
user_pref("devtools.toolbox.perspective", "bottom");

// fără dialoguri/ferestre care ar bloca testele
user_pref("browser.shell.checkDefaultBrowser", false);
user_pref("browser.startup.page", 0);
user_pref("browser.startup.homepage_override.mstone", "ignore");
user_pref("browser.aboutwelcome.enabled", false);
user_pref("browser.tabs.warnOnClose", false);
user_pref("browser.tabs.warnOnOpen", false);
user_pref("browser.sessionstore.resume_from_crash", false);
user_pref("browser.warnOnQuit", false);
user_pref("browser.tabs.closeWindowWithLastTab", false);
user_pref("datareporting.policy.dataSubmissionEnabled", false);
user_pref("datareporting.healthreport.uploadEnabled", false);
user_pref("toolkit.telemetry.enabled", false);
user_pref("toolkit.telemetry.unified", false);
user_pref("app.normandy.enabled", false);
user_pref("app.update.signon.required", false);
user_pref("signon.rememberSignons", false);
user_pref("network.captive-portal-service.enabled", false);
user_pref("browser.contentblocking.category", "standard");
