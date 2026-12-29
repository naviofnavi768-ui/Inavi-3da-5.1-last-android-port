#!/usr/bin/env python3
"""Apply the port's smali and manifest changes to an apktool-decoded iNavi 3DA 5.1 tree.

usage: patch_app.py <decoded directory>

Every edit states how often its original text must occur. Any mismatch aborts, so the script
cannot silently half-patch a different version of the app.
"""
import re
import sys
from pathlib import Path

ACT = "Lcom/thinkware/sundo/inavi3d/INavi3DActivity;"
INAVI = "Lcom/thinkware/sundo/inavi3d/Inavi;"
MMC = "Lcom/thinkware/sundo/inavi3dservice/MMCModule;"
CAM = "Lcom/thinkware/sundo/ieve/CamPreviewSurfaceView;"
COMPAT = "Lcom/thinkware/sundo/inavi3d/port/Compat;"


def edit(path, changes):
    """changes: (pattern, replacement, expected number of matches)"""
    text = path.read_text(encoding="utf-8")
    for pattern, new, count in changes:
        text, n = re.subn(pattern, new, text, flags=re.M)
        if n != count:
            sys.exit(f"{path.name}: expected {count} match(es), found {n}: {pattern}")
    path.write_text(text, encoding="utf-8")
    print(f"patched {path.name}")


def patch_smali(root):
    app = root / "smali/com/thinkware"

    preferences = (r"invoke-virtual (\{[^}]+\}), \S+;->getSharedPreferences\(Ljava/lang/String;I\)",
                   rf"invoke-static \1, {COMPAT}->preferences(Landroid/content/Context;Ljava/lang/String;I)")
    screen = (rf"invoke-virtual (\{{[^}}]+\}}), {ACT}->startActivity\(Landroid/content/Intent;\)V",
              rf"invoke-static \1, {COMPAT}->startActivity(Landroid/app/Activity;Landroid/content/Intent;)V")

    edit(app / "sundo/inavi3d/INavi3DActivity.smali", [
        (*preferences, 4),
        # Android 5+: service intents have to be explicit.
        (rf"^    invoke-virtual \{{p0, (v\d+)[^}}]*\}}, {ACT}->(?:start|bind)Service\(",
         rf"    invoke-static {{p0, \1}}, {COMPAT}->explicitService(Landroid/content/Context;Landroid/content/Intent;)V\n\n\g<0>", 7),
        # Two-finger input: getX/getY take an index (0 or 1), not a pointer id. The id of the second
        # finger can be 2 or higher, which throws.
        (r"invoke-virtual \{p1, v0\}, Landroid/view/MotionEvent;->getPointerId\(I\)I\n\n    move-result (v[67])$",
         r"move \1, v0", 2),
        # Leaving the app before the service is connected.
        (rf"(    iget-object v3, p0, {ACT}->GuidenceBinder:\S+\n)(\n    invoke-interface \{{v3\}}, \S+->stopAllThread\(\)V)",
         r"\1\n    if-eqz v3, :goto_0\n\2", 1),
        (rf"(    iget-object v3, p0, {ACT}->GuidenceServiceName:\S+\n)(\n    invoke-virtual \{{v3\}}, \S+->getClassName\(\))",
         r"\1\n    if-eqz v3, :goto_1\n\2", 1),
        # Incomplete map folder: report the missing file instead of starting the native code.
        (r"^\.method private _InitMapDirectory\(\)I$", rf""".method private _InitMapDirectory()I
    .locals 1

    invoke-direct {{p0}}, {ACT}->_InitMapDirectoryOriginal()I

    move-result v0

    if-nez v0, :cond_0

    sget-object v0, {ACT}->kStorageRoot:Ljava/lang/String;

    invoke-static {{v0}}, {COMPAT}->checkMap(Ljava/lang/String;)I

    move-result v0

    :cond_0
    return v0
.end method

.method private _InitMapDirectoryOriginal()I""", 1),
        (r"(    invoke-static \{p1\}, \S+ErrorType;->GetErrorMessage\(I\)Ljava/lang/String;\n\n    move-result-object (v\d+)\n)",
         rf"\1\n    invoke-static {{p1, \2}}, {COMPAT}->errorMessage(ILjava/lang/String;)Ljava/lang/String;\n\n"
         r"    move-result-object \2\n", 1),
    ])
    edit(app / "sundo/inavi3d/INavi3DActivity$1.smali", [(*screen, 2)])
    edit(app / "adpd/wbsinterface/WBSServiceJni.smali", [(*preferences, 1)])

    edit(app / "sundo/inavi3d/DPView$1.smali", [
        (r"    if-nez v0, :cond_0\n\n    move-object v0, v3$",
         rf"    if-nez v0, :cond_0\n\n    invoke-static {{p1, p2}}, {COMPAT}->fallbackConfig("
         r"Ljavax/microedition/khronos/egl/EGL10;Ljavax/microedition/khronos/egl/EGLDisplay;)"
         r"Ljavax/microedition/khronos/egl/EGLConfig;\n\n    move-result-object v0", 1),
    ])

    # The original method keeps its body under a new name; a wrapper takes over the old one.
    edit(app / "sundo/inavi3dservice/MMCModule.smali", [
        (r"^\.method private createLocationManager\(\)V$", rf""".method private createLocationManager()V
    .locals 1

    :try_start_0
    invoke-direct {{p0}}, {MMC}->createLocationManagerOriginal()V
    :try_end_0
    .catch Ljava/lang/RuntimeException; {{:try_start_0 .. :try_end_0}} :catch_0

    :goto_0
    return-void

    :catch_0
    move-exception v0

    invoke-static {{v0}}, {COMPAT}->locationUnavailable(Ljava/lang/RuntimeException;)V

    goto :goto_0
.end method

.method private createLocationManagerOriginal()V""", 1),
        # Android 17 has deleted the setting read here, so GPS always counted as switched off.
        (r"^(\.method private isLocationProviderEnabled\(\S+\)Z)\n[\s\S]*?\n(\.end method)$", rf"""\1
    .locals 1

    iget-object v0, p0, {MMC}->m_ctxtParent:Landroid/content/Context;

    invoke-static {{v0, p2}}, {COMPAT}->providerEnabled(Landroid/content/Context;Ljava/lang/String;)Z

    move-result v0

    return v0
\2""", 1),
    ])
    edit(app / "sundo/ieve/CamPreviewSurfaceView.smali", [
        (r"^\.method public surfaceChanged\(Landroid/view/SurfaceHolder;III\)V$",
         rf""".method public surfaceChanged(Landroid/view/SurfaceHolder;III)V
    .locals 2

    iget-object v1, p0, {CAM}->mContext:Landroid/content/Context;

    invoke-static {{v1}}, {COMPAT}->cameraAllowed(Landroid/content/Context;)Z

    move-result v0

    if-eqz v0, :goto_0

    :try_start_0
    invoke-direct {{p0, p1, p2, p3, p4}}, {CAM}->surfaceChangedOriginal(Landroid/view/SurfaceHolder;III)V
    :try_end_0
    .catch Ljava/lang/RuntimeException; {{:try_start_0 .. :try_end_0}} :catch_0

    :goto_0
    return-void

    :catch_0
    move-exception v0

    invoke-static {{v1, v0}}, {COMPAT}->cameraFailed(Landroid/content/Context;Ljava/lang/RuntimeException;)V

    goto :goto_0
.end method

.method private surfaceChangedOriginal(Landroid/view/SurfaceHolder;III)V""", 1),
    ])
    edit(app / "sundo/inavi3d/Inavi.smali", [
        # PVRTC compat: hook glCompressedTexImage2D right after libInavi3D.so is loaded
        (r"(    invoke-static \{v3\}, Ljava/lang/System;->loadLibrary\(Ljava/lang/String;\)V\n)(    :try_end_0)",
         rf"\1\n    invoke-static {{}}, {COMPAT}->loadPvrtcCompat()V\n\n\2", 1),
        (r"^\.method private static _CheckData\(\)I$", rf""".method private static _CheckData()I
    .locals 1

    invoke-static {{}}, {INAVI}->_CheckDataOriginal()I

    const/4 v0, 0x0

    return v0
.end method

.method private static _CheckDataOriginal()I""", 1),
        # GetDRMString: null SDRM4MMC crashes native CBAuthorizeDRM (strlen(NULL) → SIGSEGV)
        (r"(    invoke-virtual \{v0\}, \S+/AuthDRM;->GetSDRM4MMC\(\)Ljava/lang/String;\n\n    move-result-object v0)\n(\n    \.line \d+\n    :goto_0\n    return-object v0)",
         r'\1\n\n    if-nez v0, :goto_0\n\n    const-string v0, ""\2', 1),
    ])


# A change that is not listed here restarts the activity, and its onDestroy ends the process.
CONFIG_CHANGES = ("mcc|mnc|locale|touchscreen|keyboard|keyboardHidden|navigation|screenLayout|fontScale|uiMode|"
                  "orientation|density|screenSize|smallestScreenSize|layoutDirection|colorMode")


def patch_manifest(root):
    launcher = r"""\s*<intent-filter>\s*<action android:name="android\.intent\.action\.MAIN"/>\s*""" \
               r"""<category android:name="android\.intent\.category\.LAUNCHER"/>\s*</intent-filter>"""
    start = f"""
        <activity android:configChanges="{CONFIG_CHANGES}" android:label="@string/app_name" android:name=".port.StartActivity" android:theme="@android:style/Theme.Translucent.NoTitleBar.Fullscreen">
            <intent-filter>
                <action android:name="android.intent.action.MAIN"/>
                <category android:name="android.intent.category.LAUNCHER"/>
            </intent-filter>
        </activity>"""
    edit(root / "AndroidManifest.xml", [
        (launcher, "", 1),
        (r'android:configChanges="keyboardHidden\|orientation"', f'android:configChanges="{CONFIG_CHANGES}"', 1),
        (r"(<application [^>]*>)", rf"\1{start}", 1),
        (r'(    <uses-permission android:name="android\.permission\.WRITE_EXTERNAL_STORAGE"/>\n)',
         r'    <uses-permission android:name="android.permission.READ_EXTERNAL_STORAGE"/>\n\1', 1),
    ])


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    tree = Path(sys.argv[1])
    patch_smali(tree)
    patch_manifest(tree)
