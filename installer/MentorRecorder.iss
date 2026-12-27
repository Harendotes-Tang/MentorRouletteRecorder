; MentorRecorder / 导随记录器 — Inno Setup script.
;
; Built by scripts/package.ps1 (which passes AppVersion, StageDir and OutputDir) or by
; hand:  ISCC.exe /DAppVersion=<version> installer\MentorRecorder.iss   (no default exists)
; The version may be a prerelease (1.4.0-beta.1); see the AppVersionNumeric note below.
;
; What the installer bundles: the staged release directory (Desktop + self-contained
; Collector, Qt and MinGW runtimes, licences, docs). What it does NOT bundle: Npcap. The
; Npcap free licence forbids redistribution, so when Npcap is missing the installer
; downloads the official installer from npcap.com (pinned version + SHA-256) and runs it;
; the user completes the Npcap wizard themselves. See docs/build-and-package.md.

; Inno Setup 6.7 or newer: RedirectionGuard in [Setup] first appears in 6.7.0, and an older
; compiler would reject it without saying that the compiler is what is too old.
#if Ver < EncodeVer(6,7,0)
  #error Inno Setup 6.7 or newer is required (RedirectionGuard). Update it: winget upgrade JRSoftware.InnoSetup
#endif

; The version has exactly one source: Directory.Build.props (<VersionPrefix> plus the
; optional <VersionSuffix>). There is deliberately no fallback, because a literal here would
; drift from it. scripts/package.ps1 passes /DAppVersion; a hand run must pass it too.
;
; AppVersion is the full string a person reads and may carry a prerelease suffix
; (1.4.0-beta.1). VersionInfoVersion cannot: it becomes the setup executable's Win32
; VERSIONINFO resource, whose fields are four numbers, and ISCC refuses anything else. The
; numeric part is therefore derived below rather than written out a second time.
#ifndef AppVersion
  #error AppVersion is not defined. Run scripts/package.ps1, or pass /DAppVersion=x.y.z[-beta.N]
#endif
#ifndef AppVersionNumeric
  #if Pos("-", AppVersion) > 0
    #define AppVersionNumeric Copy(AppVersion, 1, Pos("-", AppVersion) - 1)
  #else
    #define AppVersionNumeric AppVersion
  #endif
#endif
#ifndef StageDir
  #define StageDir "..\artifacts\MentorRecorder-" + AppVersion + "-win-x64"
#endif
#ifndef OutputDir
  #define OutputDir "..\artifacts"
#endif

#define AppName "导随记录器"
#define AppNameEn "MentorRecorder"
#define AppExe "MentorRecorder.Desktop.exe"
#define RepoUrl "https://github.com/Harendotes-Tang/MentorRouletteRecorder"
#define NpcapVersion "1.88"
#define NpcapUrl "https://npcap.com/dist/npcap-1.88.exe"
#define NpcapSha256 "a2f4ec1e5ea353ff67efd24b2ebf081ba44532410fae8d5e146af0310aa4f56b"
#define SetupBaseName "MentorRecorder-" + AppVersion + "-setup"
; The floor the runtimes set: Qt 6.12 supports Windows 10 from version 1809 (build 17763)
; and the self-contained .NET 8 runtime needs 1607, so 1809 is the requirement. Checked in
; InitializeSetup with a message that names the version, rather than through MinVersion
; alone, whose refusal does not say what would be enough.
#define MinWindowsBuild 17763
#define MinWindowsName "Windows 10 1809"

[Setup]
AppId={{7D5B1C2E-6A3F-4C0B-9E1D-2F8A4B6C9D01}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=MentorRecorder contributors
AppPublisherURL={#RepoUrl}
AppSupportURL={#RepoUrl}/issues
AppUpdatesURL={#RepoUrl}/releases
; Default to D:\MentorRecorder when D: is a fixed local disk with room for the package (the
; user's preference), otherwise Program Files - see DefaultInstallDir in [Code]. The
; directory page is always shown, so the location remains a choice.
DefaultDirName={code:DefaultInstallDir}
DisableDirPage=no
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName}
OutputDir={#OutputDir}
OutputBaseFilename={#SetupBaseName}
SetupIconFile=..\src\Desktop\resources\app\app.ico
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
; Setup and Uninstall run elevated and work below a folder that, on a data drive such as D:,
; ordinary users may have created or filled before installation. RedirectionGuard (Windows 11
; and Windows 10 22H2) stops both from following a junction or symbolic link that an
; unelevated process created; ProtectInstallDirectory in [Code] refuses such links itself,
; which is what covers older Windows. Written out because it is a security setting.
RedirectionGuard=yes
LicenseFile={#StageDir}\LICENSE
; The Restart Manager finds MentorRecorder.Desktop.exe / MentorRecorder.Collector.exe
; under {app} and Setup asks before closing them (CloseApplicationsFilter defaults to
; *.exe,*.dll,*.chm, and "yes" - not "force" - means the user is prompted, never killed
; behind their back). They are not restarted afterwards: the [Run] entry below is how
; the application comes back, and only if the user asks for it. Setup closes them when the
; installation process starts - after CurStepChanged(ssInstall), right before [InstallDelete]
; (PerformInstall in the Inno Setup source) - so nothing that needs them gone may run at
; ssInstall; the code folders are cleared from the first [InstallDelete] entry instead
; (StagePreviousPayload), where a user who kept the application running is told to close it.
CloseApplications=yes
RestartApplications=no
MinVersion=10.0
ShowLanguageDialog=yes
; Always offer the chooser for interactive installs and upgrades, preset to the Windows display
; language, so a player who cannot read Chinese is not met by a Chinese dialog: an exact LanguageID
; match first, then the primary language (Traditional and Simplified Chinese never stand in for each
; other), then the first [Languages] entry - English, the one most players of any other language read.
; The primary-language step is what serves the Chinese display languages without an entry of their
; own: Inno's help ("[Languages] section") excludes only the other script there, so zh-HK and zh-MO
; (Traditional) match chinesetraditional ($0404) and zh-SG (Simplified) matches chinesesimplified
; ($0804) - which is why each .isl keeps exactly those LanguageIDs.
; An explicitly supplied /LANG can still choose a registered language.
LanguageDetectionMethod=uilanguage
UsePreviousLanguage=no
VersionInfoVersion={#AppVersionNumeric}
VersionInfoProductName={#AppNameEn}
VersionInfoDescription={#AppNameEn} Setup
VersionInfoCopyright=GPL-3.0-or-later

[Languages]
; English first: it is what Setup falls back to when the Windows display language is none of these.
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "chinesesimplified"; MessagesFile: "ChineseSimplified.isl"
Name: "chinesetraditional"; MessagesFile: "ChineseTraditional.isl"
Name: "japanese"; MessagesFile: "compiler:Languages\Japanese.isl"

[CustomMessages]
chinesesimplified.NpcapPageTitle=自动记录需要 Npcap
chinesesimplified.NpcapPageSubtitle=本软件依赖 Npcap 被动读取网卡上的游戏流量
chinesesimplified.NpcapPageText=检测到本机没有安装 Npcap。%n%nNpcap 的免费许可证不允许随本软件一起分发，所以安装程序会从官网 npcap.com 下载 Npcap {#NpcapVersion} 的官方安装程序（已校验 SHA-256）并启动它。%n%n请在 Npcap 的安装向导里保持默认选项，特别是勾选“Install Npcap in WinPcap API-compatible Mode”，完成后回到这里继续。%n%n如果稍后想手动安装，也可以随时从 https://npcap.com 下载。
chinesesimplified.NpcapDownloadFailed=下载 Npcap 失败：%1%n%n安装会继续，但在你手动安装 Npcap 之前软件无法抓包。请到 https://npcap.com 下载并安装。
chinesesimplified.NpcapStillMissing=Npcap 仍未安装。安装会继续，但在安装 Npcap 之前，软件无法抓包。请到 https://npcap.com 下载并安装。
chinesesimplified.UserDataRemaining=部分记录数据未能删除。请关闭占用文件的程序，然后手动检查并清理以下文件夹：%n%n%1
chinesesimplified.RemoveUserData=是否同时删除本机的记录数据（%1）？%n%n选择“否”会保留你的导随记录、备份和设置，以便重新安装后继续使用。%n%n备注图片保存在“%2”中，无论选择哪一项都会保留。如果不再需要，请在卸载完成后手动删除该文件夹。
chinesesimplified.InstallDirIsLink=所选的安装文件夹“%1”是一个链接（联接点或符号链接），实际指向别处的文件夹。%n%n为防止程序文件被安装或授权到链接所指的位置，请选择一个普通文件夹。
chinesesimplified.InstallDirNotEmpty=所选的文件夹“%1”中已有其他文件。%n%n为防止程序文件被篡改，安装程序会把安装文件夹设为只有管理员可以修改、其他用户只能读取和运行，这同样会作用到其中原有的文件。请选择一个新的或空的文件夹。
chinesesimplified.InstallDirIsDriveRoot=不能把软件直接安装到整个磁盘的根目录（“%1”）。%n%n磁盘根目录通常允许本机所有用户在其中新建和改名文件夹，安装程序无法像保护普通文件夹那样保护它。请选择该磁盘上的一个子文件夹（例如 D:\MentorRecorder），而不是磁盘根目录本身。
chinesesimplified.InstallDirCreateFailed=无法创建安装文件夹“%1”，安装已停止。请重新运行安装程序并选择其他位置。
chinesesimplified.InstallDirProtectFailed=无法为安装文件夹“%1”设置访问权限（错误码 %2），安装已停止。%n%n安装程序必须把该文件夹设为只有管理员可以修改，否则本机的其他用户可以篡改程序文件。该位置可能不在本机的 NTFS 磁盘上（例如 U 盘、FAT32 或 exFAT 分区、网络位置）。请重新运行安装程序，选择本机 NTFS 磁盘上的文件夹。
chinesesimplified.InstallDirFileIsLink=安装文件夹中的文件“%1”是指向别处文件的链接（硬链接或符号链接），或者安装程序无法确认它不是链接，安装已停止。%n%n安装程序会把安装文件夹中原有的文件设为只有管理员可以修改；如果这个文件是链接，这项改动就会落到与它相连的另一个文件上。请删除这个文件（如果它是链接，与它相连的文件不受影响），然后重新运行安装程序。
chinesesimplified.InstallDirUnknownFolder=安装文件夹中的“%1”不是本软件的文件夹，安装已停止。%n%n程序运行时可能会从安装文件夹里的子文件夹加载组件。这个文件夹可能是其他人在安装之前放进来的，安装程序无法确认其中的内容是否安全，也不会自行删除它。如果你不认识它，请删除它；如果里面是你自己的文件，请把它移到别处。然后重新运行安装程序。
chinesesimplified.UpgradeMoveFailed=无法保留旧版本的文件或文件夹“%1”，安装已停止。请关闭正在使用它的程序，确认有移动权限后重新运行安装程序。
chinesesimplified.UpgradeBackupRemaining=未能完成旧版本备份的清理或恢复。保留的旧文件位于“%1”。请保留该文件夹，查看安装日志。
chinesesimplified.UpgradeBackupInUse=上次更新留下的旧版本文件“%1”仍在使用中，暂时无法清理，安装已停止。请重新启动电脑，然后重新运行安装程序。
chinesesimplified.NoteImagesIsLink=安装文件夹中的“%1”是一个链接（联接点或符号链接），而不是普通文件夹，安装已停止。%n%n安装程序会允许本机所有用户在这个文件夹中保存备注图片；如果它是链接，这项写入权限就会落到链接所指的位置。请删除这个链接（链接所指的文件夹不受影响），然后重新运行安装程序。
chinesesimplified.NoteImagesGrantFailed=无法为安装文件夹中的“%1”设置访问权限（错误码 %2），安装已停止。%n%n这个文件夹用来保存备注图片，安装程序需要允许本机所有用户在其中保存和删除图片，但没有设置成功。请重新运行安装程序。
chinesesimplified.LaunchAfterInstall=启动 {#AppName}
chinesesimplified.WindowsTooOld=这台电脑的 Windows 版本太旧（%1）。%n%n{#AppName} 需要 {#MinWindowsName}（内部版本 {#MinWindowsBuild}）或更新的 64 位 Windows 10 / Windows 11。请先通过 Windows 更新升级系统，再运行本安装程序。
chinesesimplified.Arm64Windows10=这台电脑是 ARM 处理器上的 Windows 10。%n%n{#AppName} 是 64 位 x86 程序，Windows 10 on ARM 不能运行它；需要 Windows 11 on ARM 或 x64 电脑。
chinesesimplified.Arm64Notice=这台电脑是 ARM 处理器上的 Windows 11。%n%n{#AppName} 是 64 位 x86 程序，将通过系统的 x64 模拟运行；界面与手动记录可用，但通过 Npcap 抓包尚未在 ARM 设备上验证。
chinesesimplified.MediaFoundationMissing=这台电脑的 Windows 没有 Media Foundation（通常是“N”版本）。%n%n软件可以正常安装和记录，但语音播报无法出声。需要播报的话，请在“设置 → 应用 → 可选功能”里安装“媒体功能包（Media Feature Pack）”。
english.NpcapPageTitle=Automatic recording requires Npcap
english.NpcapPageSubtitle=This application reads game traffic passively through Npcap
english.NpcapPageText=Npcap is not installed on this computer.%n%nThe Npcap free licence does not allow it to be redistributed with this application, so Setup will download the official Npcap {#NpcapVersion} installer from npcap.com (SHA-256 verified) and start it.%n%nKeep the defaults in the Npcap wizard, in particular "Install Npcap in WinPcap API-compatible Mode", then return here to continue.%n%nYou can also install it later from https://npcap.com.
english.NpcapDownloadFailed=Downloading Npcap failed: %1%n%nSetup will continue, but packet capture won't work until Npcap is installed. Please download and install it from https://npcap.com.
english.NpcapStillMissing=Npcap is still not installed. Setup will continue, but packet capture won't work until Npcap is installed. Please download and install it from https://npcap.com.
english.UserDataRemaining=Some recorded data could not be deleted. Close any programs using these files, then check and clean up this folder manually:%n%n%1
english.RemoveUserData=Also delete the recorded data on this computer (%1)?%n%nChoose "No" to keep your records, backups and settings for a later reinstall.%n%nYour note images will stay in "%2" whichever option you choose. Delete that folder by hand after uninstalling if you no longer need them.
english.InstallDirIsLink=The selected folder "%1" is a link (a junction or symbolic link) to a folder elsewhere.%n%nChoose a regular folder so Setup won't install files or change permissions at the link destination.
english.InstallDirNotEmpty=The selected folder "%1" already contains other files.%n%nTo keep the program files from being tampered with, Setup makes the installation folder modifiable by administrators only and readable and executable by other users; that would apply to the files already there as well. Please choose a new or empty folder.
english.InstallDirIsDriveRoot=Setup cannot install into the root of an entire drive ("%1").%n%nA drive root usually lets every user of this computer create and rename folders in it, so Setup cannot protect it the way it protects an ordinary folder. Please choose a subfolder on the drive (for example D:\MentorRecorder) rather than the drive root itself.
english.InstallDirCreateFailed=The installation folder "%1" could not be created, so Setup has stopped. Please run Setup again and choose another location.
english.InstallDirProtectFailed=The access permissions of the installation folder "%1" could not be set (error code %2), so Setup has stopped.%n%nSetup must make this folder modifiable by administrators only; otherwise other users of this computer could tamper with the program files. The location may not be on a local NTFS disk (for example a USB drive, a FAT32 or exFAT partition, or a network location). Please run Setup again and choose a folder on a local NTFS disk.
english.InstallDirFileIsLink=The file "%1" in the installation folder is a link to a file elsewhere (a hard link or a symbolic link), or Setup could not confirm that it is not one, so Setup has stopped.%n%nSetup makes the files already in the installation folder modifiable by administrators only; if this file is a link, that change would land on the other file it is linked to. Please delete this file (if it is a link, the file it is linked to is not affected), then run Setup again.
english.InstallDirUnknownFolder=The folder "%1" in the installation folder does not belong to this application, so Setup has stopped.%n%nThe program may load components from folders inside its installation folder. This folder may have been placed there by someone else before Setup ran; Setup cannot tell whether what it holds is safe, and does not delete it on its own. If you do not recognise it, delete it; if it holds files of your own, move it elsewhere. Then run Setup again.
english.UpgradeMoveFailed=Setup could not set aside the old file or folder "%1" and has stopped. Close any application using it, check permission to move it, then run Setup again.
english.UpgradeBackupRemaining=Setup could not finish cleaning up or restoring the previous version. Its remaining files are in "%1". Keep that folder and check the Setup log.
english.UpgradeBackupInUse=Old files left by the previous update in "%1" are still in use and cannot be removed yet, so Setup has stopped. Restart the computer, then run Setup again.
english.NoteImagesIsLink=The "%1" folder in the installation folder is a link (a junction or symbolic link), not an ordinary folder, so Setup has stopped.%n%nSetup lets every user of this computer save note images in this folder; if it were a link, that write access would land wherever it points. Please delete the link (the folder it points to is not affected), then run Setup again.
english.NoteImagesGrantFailed=The access permissions of "%1" in the installation folder could not be set (error code %2), so Setup has stopped.%n%nThis folder holds note images, and Setup must allow every user of this computer to save and delete images in it, but could not. Please run Setup again.
english.LaunchAfterInstall=Launch {#AppNameEn}
english.WindowsTooOld=This version of Windows is too old (%1).%n%n{#AppNameEn} needs {#MinWindowsName} (build {#MinWindowsBuild}) or later, 64-bit Windows 10 or Windows 11. Please update Windows first, then run Setup again.
english.Arm64Windows10=This is Windows 10 on an ARM processor.%n%n{#AppNameEn} is a 64-bit x86 application, which Windows 10 on ARM cannot run; it needs Windows 11 on ARM or an x64 PC.
english.Arm64Notice=This is Windows 11 on an ARM processor.%n%n{#AppNameEn} is a 64-bit x86 application and will run through the system's x64 emulation. The interface and manual records work; capturing through Npcap has not been verified on ARM devices.
english.MediaFoundationMissing=This Windows has no Media Foundation (usually an "N" edition).%n%nThe application installs and records normally, but voice announcements will be silent. To hear them, install the "Media Feature Pack" under Settings > Apps > Optional features.

chinesetraditional.NpcapPageTitle=自動記錄需要 Npcap
chinesetraditional.NpcapPageSubtitle=本軟體透過 Npcap 被動讀取網路介面上的遊戲流量
chinesetraditional.NpcapPageText=偵測到這台電腦尚未安裝 Npcap。%n%nNpcap 的免費授權不允許隨本軟體一併散布，因此安裝程式會從官方網站 npcap.com 下載 Npcap {#NpcapVersion} 的官方安裝程式（已驗證 SHA-256）並啟動它。%n%n請在 Npcap 安裝精靈中保留預設選項，尤其要勾選「Install Npcap in WinPcap API-compatible Mode」，完成後回到這裡繼續。%n%n如果想稍後手動安裝，也可以隨時從 https://npcap.com 下載。
chinesetraditional.NpcapDownloadFailed=下載 Npcap 失敗：%1%n%n安裝會繼續，但在您手動安裝 Npcap 之前，軟體無法擷取封包。請至 https://npcap.com 下載並安裝。
chinesetraditional.NpcapStillMissing=Npcap 仍未安裝。安裝會繼續，但在安裝 Npcap 之前，軟體無法擷取封包。請至 https://npcap.com 下載並安裝。
chinesetraditional.UserDataRemaining=部分記錄資料無法刪除。請關閉使用檔案的程式，然後手動檢查並清理以下資料夾：%n%n%1
chinesetraditional.RemoveUserData=是否同時刪除這台電腦上的記錄資料（%1）？%n%n選擇「否」會保留您的導隨記錄、備份和設定，以便重新安裝後繼續使用。%n%n備註圖片儲存在「%2」中，無論選擇哪一項都會保留。如果不再需要，請在解除安裝完成後手動刪除該資料夾。
chinesetraditional.InstallDirIsLink=選取的安裝資料夾「%1」是一個連結（接合點或符號連結），實際指向其他位置的資料夾。%n%n為避免將程式檔案安裝至連結指向的位置，或變更該位置的存取權限，請選擇一般資料夾。
chinesetraditional.InstallDirNotEmpty=選取的資料夾「%1」中已有其他檔案。%n%n為避免程式檔案遭到竄改，安裝程式會將安裝資料夾設為僅系統管理員可以修改，其他使用者只能讀取和執行；其中原有的檔案也會套用相同權限。請選擇新的或空白的資料夾。
chinesetraditional.InstallDirIsDriveRoot=無法將軟體直接安裝至整個磁碟機的根目錄（「%1」）。%n%n磁碟機根目錄通常允許這台電腦上的所有使用者在其中建立及重新命名資料夾，安裝程式無法像保護一般資料夾一樣保護它。請選擇該磁碟機上的子資料夾（例如 D:\MentorRecorder），而非磁碟機根目錄本身。
chinesetraditional.InstallDirCreateFailed=無法建立安裝資料夾「%1」，安裝已停止。請重新執行安裝程式並選擇其他位置。
chinesetraditional.InstallDirProtectFailed=無法設定安裝資料夾「%1」的存取權限（錯誤碼 %2），安裝已停止。%n%n安裝程式必須將該資料夾設為僅系統管理員可以修改，否則這台電腦上的其他使用者可以竄改程式檔案。該位置可能不在本機的 NTFS 磁碟上（例如隨身碟、FAT32 或 exFAT 分割區、網路位置）。請重新執行安裝程式，選擇本機 NTFS 磁碟上的資料夾。
chinesetraditional.InstallDirFileIsLink=安裝資料夾中的檔案「%1」是指向其他位置檔案的連結（硬式連結或符號連結），或安裝程式無法確認它不是連結，因此安裝已停止。%n%n安裝程式會將安裝資料夾中原有的檔案設為僅系統管理員可以修改；如果此檔案是連結，這項變更就會影響與它連結的另一個檔案。請刪除此檔案（若它是連結，與它連結的檔案不受影響），然後重新執行安裝程式。
chinesetraditional.InstallDirUnknownFolder=安裝資料夾中的「%1」不是本軟體的資料夾，安裝已停止。%n%n程式執行時可能會從安裝資料夾內的子資料夾載入元件。這個資料夾可能是其他人在安裝前放入的，安裝程式無法確認其中的內容是否安全，也不會自行刪除。如果您不認識它，請將它刪除；如果其中有您自己的檔案，請將它移至其他位置。然後重新執行安裝程式。
chinesetraditional.UpgradeMoveFailed=無法保留舊版本的檔案或資料夾「%1」，安裝已停止。請關閉正在使用它的程式，確認有移動權限後重新執行安裝程式。
chinesetraditional.UpgradeBackupRemaining=無法完成舊版本備份的清理或還原。保留的舊檔案位於「%1」。請保留該資料夾並查看安裝記錄。
chinesetraditional.UpgradeBackupInUse=上次更新留下的舊版本檔案「%1」仍在使用中，暫時無法清理，安裝已停止。請重新啟動電腦，然後重新執行安裝程式。
chinesetraditional.NoteImagesIsLink=安裝資料夾中的「%1」是一個連結（接合點或符號連結），而非一般資料夾，安裝已停止。%n%n安裝程式會允許這台電腦上的所有使用者在此資料夾中儲存備註圖片；如果它是連結，這項寫入權限就會套用到連結指向的位置。請刪除此連結（連結指向的資料夾不受影響），然後重新執行安裝程式。
chinesetraditional.NoteImagesGrantFailed=無法設定安裝資料夾中「%1」的存取權限（錯誤碼 %2），安裝已停止。%n%n此資料夾用來儲存備註圖片，安裝程式必須允許這台電腦上的所有使用者在其中儲存及刪除圖片，但設定失敗。請重新執行安裝程式。
chinesetraditional.LaunchAfterInstall=啟動 {#AppName}
chinesetraditional.WindowsTooOld=這台電腦的 Windows 版本太舊（%1）。%n%n{#AppName} 需要 {#MinWindowsName}（組建 {#MinWindowsBuild}）或更新的 64 位元 Windows 10 / Windows 11。請先透過 Windows Update 更新系統，再執行此安裝程式。
chinesetraditional.Arm64Windows10=這台電腦使用 ARM 處理器上的 Windows 10。%n%n{#AppName} 是 64 位元 x86 程式，Windows 10 on ARM 無法執行；需要 Windows 11 on ARM 或 x64 電腦。
chinesetraditional.Arm64Notice=這台電腦使用 ARM 處理器上的 Windows 11。%n%n{#AppName} 是 64 位元 x86 程式，將透過系統的 x64 模擬執行；介面與手動記錄可用，但透過 Npcap 擷取封包尚未在 ARM 裝置上驗證。
chinesetraditional.MediaFoundationMissing=這台電腦的 Windows 沒有 Media Foundation（通常是「N」版本）。%n%n軟體可以正常安裝及記錄，但語音播報不會發出聲音。若需要播報，請在「設定 → 應用程式 → 選用功能」中安裝「媒體功能套件（Media Feature Pack）」。
japanese.NpcapPageTitle=自動記録には Npcap が必要です
japanese.NpcapPageSubtitle=このソフトウェアは Npcap を通じてゲームの通信を受動的に読み取ります
japanese.NpcapPageText=このコンピューターには Npcap がインストールされていません。%n%nNpcap の無料ライセンスでは本ソフトウェアへの同梱が認められていないため、セットアップは公式サイト npcap.com から Npcap {#NpcapVersion} の公式インストーラー（SHA-256 検証済み）をダウンロードして起動します。%n%nNpcap のセットアップでは既定の設定を維持し、特に「Install Npcap in WinPcap API-compatible Mode」を有効にしてください。完了したら、この画面に戻って続行してください。%n%n後で手動でインストールする場合も、https://npcap.com からダウンロードできます。
japanese.NpcapDownloadFailed=Npcap のダウンロードに失敗しました：%1%n%nセットアップは続行しますが、Npcap を手動でインストールするまではパケットをキャプチャできません。https://npcap.com からダウンロードしてインストールしてください。
japanese.NpcapStillMissing=Npcap がまだインストールされていません。セットアップは続行しますが、Npcap をインストールするまではパケットをキャプチャできません。https://npcap.com からダウンロードしてインストールしてください。
japanese.UserDataRemaining=一部の記録データを削除できませんでした。ファイルを使用中のプログラムを終了してから、次のフォルダーを確認し、残ったファイルを手動で削除してください。%n%n%1
japanese.RemoveUserData=このコンピューターの記録データ（%1）も削除しますか？%n%n「いいえ」を選ぶと、記録、バックアップ、設定が保持され、再インストール後も引き続き使用できます。%n%nどちらを選んでも、メモの画像は「%2」に残ります。不要になった場合は、アンインストール完了後にそのフォルダーを手動で削除してください。
japanese.InstallDirIsLink=選択したインストールフォルダー「%1」は、別の場所にあるフォルダーへのリンク（ジャンクションまたはシンボリックリンク）です。%n%nリンク先にプログラムファイルをインストールしたり、リンク先のアクセス権を変更したりしないよう、通常のフォルダーを選択してください。
japanese.InstallDirNotEmpty=選択したフォルダー「%1」には、すでに他のファイルが存在します。%n%nプログラムファイルの改ざんを防ぐため、セットアップはインストールフォルダーを管理者のみが変更できるようにし、他のユーザーには読み取りと実行のみを許可します。この権限は、すでに存在するファイルにも適用されます。新しいフォルダーまたは空のフォルダーを選択してください。
japanese.InstallDirIsDriveRoot=ドライブ全体のルートディレクトリ（「%1」）には直接インストールできません。%n%nドライブのルートでは通常、このコンピューターのすべてのユーザーがフォルダーの作成や名前の変更を行えるため、セットアップは通常のフォルダーと同じように保護できません。ドライブのルート自体ではなく、その下のサブフォルダー（例：D:\MentorRecorder）を選択してください。
japanese.InstallDirCreateFailed=インストールフォルダー「%1」を作成できなかったため、セットアップを停止しました。セットアップを再実行し、別の場所を選択してください。
japanese.InstallDirProtectFailed=インストールフォルダー「%1」のアクセス権を設定できなかったため（エラーコード %2）、セットアップを停止しました。%n%nこのフォルダーは管理者のみが変更できるようにする必要があります。そうしないと、このコンピューターの他のユーザーがプログラムファイルを改ざんできます。指定した場所は、ローカルの NTFS ディスク上にない可能性があります（例：USB ドライブ、FAT32 または exFAT パーティション、ネットワーク上の場所）。セットアップを再実行し、ローカルの NTFS ディスク上のフォルダーを選択してください。
japanese.InstallDirFileIsLink=インストールフォルダー内のファイル「%1」が、別の場所にあるファイルへのリンク（ハードリンクまたはシンボリックリンク）であるか、リンクではないことを確認できなかったため、セットアップを停止しました。%n%nセットアップは、インストールフォルダーにすでに存在するファイルを管理者のみが変更できるようにします。このファイルがリンクの場合、その変更はリンクでつながった別のファイルにも及びます。このファイルを削除してから（リンクの場合、リンクでつながったファイルには影響しません）、セットアップを再実行してください。
japanese.InstallDirUnknownFolder=インストールフォルダー内の「%1」は本ソフトウェアのフォルダーではないため、セットアップを停止しました。%n%nプログラムは、インストールフォルダー内のサブフォルダーからコンポーネントを読み込む場合があります。このフォルダーはセットアップの実行前に他の人が置いた可能性があり、セットアップでは内容の安全性を確認できません。また、自動では削除しません。見覚えがなければ削除し、ご自身のファイルが入っている場合は別の場所に移動してください。その後、セットアップを再実行してください。
japanese.UpgradeMoveFailed=旧バージョンのファイルまたはフォルダー「%1」を退避できなかったため、セットアップを停止しました。使用中のアプリケーションを終了し、移動する権限を確認してからセットアップを再実行してください。
japanese.UpgradeBackupRemaining=旧バージョンの復元またはバックアップの削除を完了できませんでした。残りのファイルは「%1」にあります。このフォルダーを保管し、セットアップのログを確認してください。
japanese.UpgradeBackupInUse=前回の更新で残った旧バージョンのファイル「%1」がまだ使用中のため削除できず、セットアップを停止しました。コンピューターを再起動してから、セットアップを再実行してください。
japanese.NoteImagesIsLink=インストールフォルダー内の「%1」は、通常のフォルダーではなくリンク（ジャンクションまたはシンボリックリンク）であるため、セットアップを停止しました。%n%nセットアップは、このコンピューターのすべてのユーザーがこのフォルダーにメモ画像を保存できるようにします。リンクの場合、その書き込み権限はリンク先に適用されます。このリンクを削除してから（リンク先のフォルダーには影響しません）、セットアップを再実行してください。
japanese.NoteImagesGrantFailed=インストールフォルダー内の「%1」のアクセス権を設定できなかったため（エラーコード %2）、セットアップを停止しました。%n%nこのフォルダーはメモ画像の保存に使用します。セットアップは、このコンピューターのすべてのユーザーに画像の保存と削除を許可する必要がありますが、設定できませんでした。セットアップを再実行してください。
japanese.LaunchAfterInstall={#AppNameEn} を起動する
japanese.WindowsTooOld=このコンピューターの Windows は古いバージョンです（%1）。%n%n{#AppNameEn} には、{#MinWindowsName}（ビルド {#MinWindowsBuild}）以降の 64 ビット版 Windows 10 / Windows 11 が必要です。Windows Update でシステムを更新してから、セットアップを再実行してください。
japanese.Arm64Windows10=このコンピューターは ARM プロセッサー搭載の Windows 10 です。%n%n{#AppNameEn} は 64 ビットの x86 アプリケーションであり、Windows 10 on ARM では実行できません。Windows 11 on ARM または x64 PC が必要です。
japanese.Arm64Notice=このコンピューターは ARM プロセッサー搭載の Windows 11 です。%n%n{#AppNameEn} は 64 ビットの x86 アプリケーションであり、システムの x64 エミュレーションで動作します。画面の操作と手動記録は利用できますが、Npcap によるパケットキャプチャは ARM デバイスで検証されていません。
japanese.MediaFoundationMissing=このコンピューターの Windows には Media Foundation がありません（通常は「N」エディション）。%n%nソフトウェアのインストールと記録は通常どおり行えますが、音声読み上げでは音が出ません。読み上げを利用する場合は、「設定 → アプリ → オプション機能」から「メディア機能パック（Media Feature Pack）」をインストールしてください。

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[INI]
; A machine-local default only. The Desktop reads it on the first normal launch
; without an existing per-user settings file; upgrades never reset that user's choice.
; Do not write desktop.ini from an elevated installer (the account may be different).
Filename: "{app}\installer-language.ini"; Section: "Installer"; Key: "Language"; String: "{code:SelectedApplicationLanguage}"

[UninstallDelete]
Type: files; Name: "{app}\installer-language.ini"
; Created by an elevated Collector at run time (see oodle-elevated in [InstallDelete]); it may still
; hold a copy of the game program when the Collector ended unexpectedly.
Type: filesandordirs; Name: "{app}\oodle-elevated"

[InstallDelete]
; Every directory below is filled with loose files by the staging step, so an upgrade
; that simply copies over the top would leave a withdrawn protocol profile, a Qt plugin
; or a QML module from the previous version behind - and a stale protocol profile is a
; profile the selector will still offer. Clear them first, then reinstall the current
; contents. Nothing here is user data: records, backups and settings live under
; %LOCALAPPDATA%\MentorRecorder and are never touched by an upgrade.
; These folder names are also the only ones, besides note-images, that Setup lets stay in the
; install folder (ClearedDirectoryNames in [Code], which must list exactly the same names). The
; first entry arms the backup only during installation. Its name is expanded immediately
; afterwards, following Restart Manager and before any deletion. It resolves to {app},
; which always contains at least note-images, so the dirifempty entry deletes nothing.
; RegisterUpgradeTargets exposes the targets to Restart Manager during preflight. Once old
; names are staged, native wildcard deletion must not also match an unrelated 8.3 alias.
Type: dirifempty; Name: "{code:StagePreviousPayload}"; BeforeInstall: ArmUpgradeBackup
Type: filesandordirs; Name: "{app}\protocol-profiles"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\qml"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\ocr"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\plugins"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\docs"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\generic"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\iconengines"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\imageformats"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\multimedia"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\networkinformation"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\platforminputcontexts"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\platforms"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\qmltooling"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\styles"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\texttospeech"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\tls"; Check: RegisterUpgradeTargets
Type: filesandordirs; Name: "{app}\vectorimageformats"; Check: RegisterUpgradeTargets
; Not staged: an elevated Collector creates oodle-elevated at run time, administrator-only, and
; keeps its verified copies of the game program there (ElevatedOodleArea.cs, docs/privacy-boundary.md
; section 4.3). It holds only copies the Collector deletes itself, and the Collector recreates it when
; it is missing, so it is cleared like the code folders rather than refused as an unknown folder.
Type: filesandordirs; Name: "{app}\oodle-elevated"; Check: RegisterUpgradeTargets
; A DLL loose in {app}, or a planted qt.conf or qt6.conf, is loaded by the Desktop and the
; Collector from their own directory (DLL search order; Qt's settings file - Qt 6 reads qt6.conf
; there and prefers it to qt.conf when both exist, Qt documentation "Using qt.conf"). The package
; ships neither a foreign DLL nor either settings file, so clearing every top-level *.dll,
; qt.conf and qt6.conf before [Files] copies the real binaries removes anything an unprivileged
; user planted here before Setup ran (a fresh install into a folder someone pre-created, or an
; upgrade over 1.5.0, whose folder every local user could write). Any other loose file is kept,
; re-owned and reset by ProtectTopLevelFiles. The DLLs we ship are re-copied immediately
; afterwards; this is files-only, so no directory is followed. Executables are not auto-loaded
; this way and are handled by ProtectInstallDirectory (ownership), so they are not
; blanket-deleted here - that would also catch the uninstaller's own unins*.exe. The settings
; files are listed before *.dll only for readability; [InstallDelete] order does not matter.
Type: files; Name: "{app}\qt.conf"; Check: RegisterUpgradeTargets
Type: files; Name: "{app}\qt6.conf"; Check: RegisterUpgradeTargets
Type: files; Name: "{app}\*.dll"; Check: RegisterUpgradeTargets
; 1.5.0 and earlier installed the application manifest as a side file. It is embedded in the
; executable now and no longer shipped, so an upgrade removes the old copy.
Type: files; Name: "{app}\MentorRecorder.Desktop.exe.manifest"; Check: RegisterUpgradeTargets
; Remove the uninstall shortcut names shipped in earlier installers. These are the
; UninstallProgram messages of the four supported installer languages with AppName inserted.
; Keep these historical names even if a translation changes. [Icons] creates today's name.
Type: files; Name: "{group}\Uninstall {#AppName}.lnk"
Type: files; Name: "{group}\卸载 {#AppName}.lnk"
Type: files; Name: "{group}\解除安裝 {#AppName}.lnk"
Type: files; Name: "{group}\{#AppName} をアンインストールする.lnk"

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Dirs]
; Note images are user data stored beside the application. The rest of {app} is writable by
; administrators only; this subtree alone lets ordinary users write, including in Program
; Files. Both are set by ProtectInstallDirectory in [Code], before this section runs, and
; without propagation: a Permissions parameter here would go through SetNamedSecurityInfo,
; which pushes the grant onto every file already inside - including a file that is merely a
; hard link to a file elsewhere. This entry is kept for its flag: the folder survives upgrades
; and uninstalls.
Name: "{app}\note-images"; Flags: uninsneveruninstall

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#AppExe}"
Name: "{group}\{cm:UninstallProgram,{#AppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#AppExe}"; Description: "{cm:LaunchAfterInstall}"; Flags: nowait postinstall skipifsilent runasoriginaluser

[Code]
const
  UserDataRegKey = 'SOFTWARE\MentorRecorder';
  UserDataRegValue = 'UserLocalAppData';
  // The login entry the Desktop writes in the user's own registry when 开机启动 is on
  // (AppSettings.cpp, kRunKey and kRunValue): HKCU\RunKey, value RunValueName. Setup never writes
  // it; the uninstaller removes it (RemoveLoginEntry).
  RunKey = 'Software\Microsoft\Windows\CurrentVersion\Run';
  RunValueName = 'MentorRecorder';
  { GetDriveType return values (winbase.h). Only a fixed local disk may be defaulted to. }
  DriveFixed = 3;
  { The staged package is ~150 MB and the database grows with play history; a drive with
    less than this free is not somewhere to silently propose installing. }
  RequiredFreeMegabytes = 512;
  // The subfolder of {app} that holds note images (see [Dirs]): the only part of the
  // install folder ordinary users may write to.
  NoteImagesDirName = 'note-images';
  UpgradeBackupName = '.mr-upgrade-previous';
  // Written into UpgradeBackup when an installation that has committed cannot delete it (an old
  // module is still mapped). Its presence is what tells the next Setup that the folder holds only
  // superseded files and may be deleted; a backup without it is a failed restore and is kept.
  UpgradeRetiredMarker = '.mr-upgrade-committed';
  // MOVEFILE_DELAY_UNTIL_REBOOT (winbase.h): with no new name, MoveFileExW deletes the entry when
  // Windows next starts - a directory only if it is empty by then.
  MoveFileDelayUntilReboot = 4;
  // SE_FILE_OBJECT (accctrl.h) and DACL_SECURITY_INFORMATION (winnt.h), for DaclOf.
  SeFileObject = 1;
  DaclInformation = 4;
  // The folders [InstallDelete] removes whole before [Files] recreates them, in lower case and
  // each between bars. Keep it equal to the filesandordirs names there (checked by
  // tools/package-verification/test_installer_directories.py); with note-images they are the
  // only folders Setup lets stay in {app} (RefuseUnknownTopLevelDirectories).
  ClearedDirectoryNames = '|protocol-profiles|qml|ocr|plugins|docs|generic|iconengines|imageformats|multimedia|networkinformation|platforminputcontexts|platforms|qmltooling|styles|texttospeech|tls|vectorimageformats|oodle-elevated|';
  // Ownership and per-file resets, applied by ProtectInstallDirectory and ProtectTopLevelFiles.
  // Accounts are named by well-known SID, never by name, because Windows localises the names
  // ("Users" is "用户" on a Chinese system): S-1-5-32-544 is Administrators. /L makes icacls act
  // on a link itself, never on what a link points to. Neither propagates: an owner is not
  // inherited, and /reset on a single file has nothing below it to reach.
  IcaclsOwnerArgs = '/setowner *S-1-5-32-544 /L /Q';
  IcaclsResetArgs = '/reset /L /Q';
  // The DACLs of {app} and of note-images, set by ApplyDacl through SetFileSecurityW, which -
  // unlike icacls and SetNamedSecurityInfo - changes the named folder only and propagates
  // nothing to what already sits below it. SDDL: P protected (nothing inherited from the
  // parent), AI auto-inherit marker (SetFileSecurityW does not keep it, so a DACL read back is
  // compared with IsSameDacl), every entry OICI (inherited by the files and folders created
  // inside afterwards); BA Administrators and SY SYSTEM full control (FA); BU Users read and
  // execute (0x1200a9) in {app}, modify (0x1301bf, the mask Inno's own "users-modify" grants) in
  // note-images. Well-known SID aliases, so no account name is localised.
  AppDirSddl = 'D:PAI(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)(A;OICI;0x1200a9;;;BU)';
  UpgradeBackupSddl = 'D:PAI(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)';
  NoteImagesSddl = 'D:PAI(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)(A;OICI;0x1301bf;;;BU)';
  // SDDL_REVISION_1 (sddl.h); DACL_SECURITY_INFORMATION (4) combined with
  // PROTECTED_DACL_SECURITY_INFORMATION ($80000000) (winnt.h).
  SddlRevision1 = 1;
  ProtectedDaclInformation = $80000004;
  // CreateFileW arguments for LinkCountOf: ask for the attributes only (FILE_READ_ATTRIBUTES),
  // share everything (FILE_SHARE_READ, _WRITE and _DELETE), open an existing entry
  // (OPEN_EXISTING), and open a reparse point itself rather than what it names
  // (FILE_FLAG_OPEN_REPARSE_POINT). Values from the Windows SDK (winnt.h, fileapi.h).
  LinkProbeAccess = $80;
  LinkProbeShare = 7;
  LinkProbeDisposition = 3;
  LinkProbeFlags = $00200000;
  // FinalPathOf opens a folder (FILE_FLAG_BACKUP_SEMANTICS) through every link on the way, with the access, sharing
  // and disposition above, and asks for its path in a buffer of FinalPathCapacity characters (the longest path Windows
  // has); GetFinalPathNameByHandleW flags 0 are FILE_NAME_NORMALIZED and VOLUME_NAME_DOS (fileapi.h).
  FinalPathFlags = $02000000;
  FinalPathCapacity = 32768;

type
  // BY_HANDLE_FILE_INFORMATION (fileapi.h): thirteen DWORDs, each FILETIME written out as its
  // two DWORDs. Pascal Script places record fields back to back with no padding, which matches
  // the C layout only because every field here is 32 bits wide - keep it that way (no Int64, no
  // nested FILETIME record). nNumberOfLinks is the eleventh DWORD, at byte offset 40.
  TByHandleFileInformation = record
    dwFileAttributes: Cardinal;
    ftCreationTimeLow: Cardinal;
    ftCreationTimeHigh: Cardinal;
    ftLastAccessTimeLow: Cardinal;
    ftLastAccessTimeHigh: Cardinal;
    ftLastWriteTimeLow: Cardinal;
    ftLastWriteTimeHigh: Cardinal;
    dwVolumeSerialNumber: Cardinal;
    nFileSizeHigh: Cardinal;
    nFileSizeLow: Cardinal;
    nNumberOfLinks: Cardinal;
    nFileIndexHigh: Cardinal;
    nFileIndexLow: Cardinal;
  end;

{ DirExists('D:\') is also true for a mounted CD, a card reader, a mapped network share and
  a USB stick, any of which would fail at the copy step or install onto removable media.
  GetDriveType asks the question that is actually meant: is D: a fixed local disk? }
function GetDriveTypeW(lpRootPathName: String): Cardinal;
  external 'GetDriveTypeW@kernel32.dll stdcall setuponly';

// For LinkCountOf. Setup is a 32-bit process (Inno Setup 6 ships only Setup.e32), so a HANDLE
// and a pointer are 32 bits: handles are Longint here (INVALID_HANDLE_VALUE is -1), the unused
// lpSecurityAttributes and hTemplateFile are passed as 0, and the BOOL results are read as
// Longint (non-zero is success). A String argument reaches a W function as a PWideChar, as in
// GetDriveTypeW above; a var record argument is passed as a pointer to the record.
function CreateFileW(lpFileName: String; dwDesiredAccess, dwShareMode: Cardinal;
  lpSecurityAttributes: Longint; dwCreationDisposition, dwFlagsAndAttributes: Cardinal;
  hTemplateFile: Longint): Longint;
  external 'CreateFileW@kernel32.dll stdcall setuponly';
function GetFileInformationByHandle(hFile: Longint;
  var lpFileInformation: TByHandleFileInformation): Longint;
  external 'GetFileInformationByHandle@kernel32.dll stdcall setuponly';
function CloseHandle(hObject: Longint): Longint;
  external 'CloseHandle@kernel32.dll stdcall setuponly';

// For ApplyDacl, with the same 32-bit conventions. The converter returns, through its var
// argument, a pointer to a self-relative security descriptor it allocated with LocalAlloc;
// that pointer is handed to SetFileSecurityW and released with LocalFree. The optional size
// output is not wanted and is passed as 0 (NULL). BOOL results: non-zero is success, and the
// Windows error of a failure is read with DLLGetLastError right after the call.
function ConvertStringSecurityDescriptorToSecurityDescriptorW(StringSecurityDescriptor: String;
  StringSDRevision: Cardinal; var SecurityDescriptor: Longint;
  SecurityDescriptorSize: Longint): Longint;
  external 'ConvertStringSecurityDescriptorToSecurityDescriptorW@advapi32.dll stdcall setuponly';
function SetFileSecurityW(lpFileName: String; SecurityInformation: Cardinal;
  pSecurityDescriptor: Longint): Longint;
  external 'SetFileSecurityW@advapi32.dll stdcall setuponly';
function LocalFree(hMem: Longint): Longint;
  external 'LocalFree@kernel32.dll stdcall setuponly';

// For DaclOf, with the same conventions. GetNamedSecurityInfoW hands back, through its last var
// argument, a LocalAlloc'd security descriptor (the four other out pointers point into it and are
// not freed separately); the converter turns it into an SDDL string it also LocalAllocs. The
// string is copied into a Pascal String of the right length with lstrcpynW.
function GetNamedSecurityInfoW(pObjectName: String; ObjectType, SecurityInfo: Cardinal;
  var ppsidOwner, ppsidGroup, ppDacl, ppSacl, ppSecurityDescriptor: Longint): Cardinal;
  external 'GetNamedSecurityInfoW@advapi32.dll stdcall setuponly';
function ConvertSecurityDescriptorToStringSecurityDescriptorW(SecurityDescriptor: Longint;
  RequestedStringSDRevision, SecurityInformation: Cardinal; var StringSecurityDescriptor: Longint;
  StringSecurityDescriptorLen: Longint): Longint;
  external 'ConvertSecurityDescriptorToStringSecurityDescriptorW@advapi32.dll stdcall setuponly';
function lstrlenW(lpString: Longint): Integer;
  external 'lstrlenW@kernel32.dll stdcall setuponly';
function lstrcpynW(lpString1: String; lpString2: Longint; iMaxLength: Integer): Longint;
  external 'lstrcpynW@kernel32.dll stdcall setuponly';

// The same five functions for UninstallDaclOf: the uninstaller cannot call a setuponly import (its
// DLL is not loaded there), and an import is either setuponly or uninstallonly.
function UninstallGetNamedSecurityInfoW(pObjectName: String; ObjectType, SecurityInfo: Cardinal;
  var ppsidOwner, ppsidGroup, ppDacl, ppSacl, ppSecurityDescriptor: Longint): Cardinal;
  external 'GetNamedSecurityInfoW@advapi32.dll stdcall uninstallonly';
function UninstallConvertSecurityDescriptorToStringSecurityDescriptorW(SecurityDescriptor: Longint;
  RequestedStringSDRevision, SecurityInformation: Cardinal; var StringSecurityDescriptor: Longint;
  StringSecurityDescriptorLen: Longint): Longint;
  external 'ConvertSecurityDescriptorToStringSecurityDescriptorW@advapi32.dll stdcall uninstallonly';
function UninstallLstrlenW(lpString: Longint): Integer;
  external 'lstrlenW@kernel32.dll stdcall uninstallonly';
function UninstallLstrcpynW(lpString1: String; lpString2: Longint; iMaxLength: Integer): Longint;
  external 'lstrcpynW@kernel32.dll stdcall uninstallonly';
function UninstallLocalFree(hMem: Longint): Longint;
  external 'LocalFree@kernel32.dll stdcall uninstallonly';

// For FinalPathOf, in the uninstaller, with the conventions of CreateFileW above. GetFinalPathNameByHandleW writes
// the path, without its terminating NUL, into the String it is given, sized beforehand, and answers its length; an
// answer as large as the buffer or larger is the size it needed, 0 a failure.
function UninstallCreateFileW(lpFileName: String; dwDesiredAccess, dwShareMode: Cardinal;
  lpSecurityAttributes: Longint; dwCreationDisposition, dwFlagsAndAttributes: Cardinal;
  hTemplateFile: Longint): Longint;
  external 'CreateFileW@kernel32.dll stdcall uninstallonly';
function UninstallGetFinalPathNameByHandleW(hFile: Longint; lpszFilePath: String;
  cchFilePath, dwFlags: Cardinal): Cardinal;
  external 'GetFinalPathNameByHandleW@kernel32.dll stdcall uninstallonly';
function UninstallCloseHandle(hObject: Longint): Longint;
  external 'CloseHandle@kernel32.dll stdcall uninstallonly';

var
  NpcapPage: TOutputMsgWizardPage;
  DownloadPage: TDownloadWizardPage;
  NpcapHandled: Boolean;
  UninstallUserDataDir: String;
  BackupArmed, BackupStaged, UpgradeCommitted: Boolean;
  UpgradeBackup: String;
  UpgradeNames: TStringList;
  MovedCount: Integer;

function DriveTypeOf(const Root: String): Cardinal;
begin
  { An unreachable import must not abort setup at the directory page. Answering
    DRIVE_UNKNOWN sends DefaultInstallDir down the Program Files branch, which is the safe
    answer for a machine we could not ask about. }
  try
    Result := GetDriveTypeW(Root);
  except
    Result := 0;
  end;
end;

function IsUsableFixedDisk(const Root: String): Boolean;
var
  FreeBytes, TotalBytes, Required: Int64;
begin
  Result := False;
  if DriveTypeOf(Root) <> DriveFixed then
    Exit;
  if not DirExists(Root) then
    Exit;
  if not GetSpaceOnDisk64(Root, FreeBytes, TotalBytes) then
    Exit;
  Required := RequiredFreeMegabytes;
  Required := Required * 1024 * 1024;
  Result := FreeBytes >= Required;
end;

function DefaultInstallDir(Param: String): String;
begin
  { The user's preference is D:\MentorRecorder, but only when D: is a fixed local disk with
    room for the package. Anything else - no D:, an optical or removable drive, a network
    mapping, a full disk - falls back to Program Files. The directory page is always shown,
    so this is a proposal, never a decision. }
  if IsUsableFixedDisk('D:\') then
    Result := 'D:\MentorRecorder'
  else
    Result := ExpandConstant('{autopf}\MentorRecorder');
end;

// True when Path is an NTFS junction or symbolic link. FindFirst reads the entry from the
// parent folder, so it describes the link itself, not the folder the link points to.
function IsReparsePoint(const Path: String): Boolean;
var
  FindRec: TFindRec;
begin
  Result := False;
  if FindFirst(RemoveBackslashUnlessRoot(Path), FindRec) then
  begin
    try
      Result := (FindRec.Attributes and FILE_ATTRIBUTE_REPARSE_POINT) <> 0;
    finally
      FindClose(FindRec);
    end;
  end;
end;

// True when Path is the root of a whole drive ("D:\" or "D:"). Such a folder has no parent
// whose ACL Setup could rely on, it is normally world-writable, and its trailing backslash
// would also break the icacls argument quoting (a drive-root target "D:\" reads as an escaped
// quote). Setup refuses it rather than install into it.
function IsDriveRoot(const Path: String): Boolean;
begin
  Result := ((Length(Path) = 3) and (Path[2] = ':') and (Path[3] = '\'))
    or ((Length(Path) = 2) and (Path[2] = ':'));
end;

// True when Dir contains anything at all.
function DirectoryHasEntries(const Dir: String): Boolean;
var
  FindRec: TFindRec;
begin
  Result := False;
  if FindFirst(AddBackslash(Dir) + '*', FindRec) then
  begin
    try
      repeat
        Result := (FindRec.Name <> '.') and (FindRec.Name <> '..');
      until Result or (not FindNext(FindRec));
    finally
      FindClose(FindRec);
    end;
  end;
end;

// True when note-images is the only thing left in Dir - which is what an uninstall leaves
// behind ([Dirs] uninsneveruninstall). A folder that holds note-images AND other content is
// deliberately not this: it is a foreign folder with a note-images planted beside other
// files, and must not pass the non-empty-folder refusal on the strength of note-images alone.
function HoldsOnlyNoteImages(const Dir: String): Boolean;
var
  FindRec: TFindRec;
  HasNoteImages, HasOther: Boolean;
begin
  HasNoteImages := False;
  HasOther := False;
  if FindFirst(AddBackslash(Dir) + '*', FindRec) then
  begin
    try
      repeat
        if (FindRec.Name <> '.') and (FindRec.Name <> '..') then
        begin
          if CompareText(FindRec.Name, NoteImagesDirName) = 0 then
            HasNoteImages := True
          else
            HasOther := True;
        end;
      until not FindNext(FindRec);
    finally
      FindClose(FindRec);
    end;
  end;
  Result := HasNoteImages and (not HasOther);
end;

// True when Dir is the folder named by the uninstall entry of this AppId, that is, where an
// earlier installation of this application went. Setup writes that entry under HKLM, where only
// an administrator can create it, in the registry view of its install mode - the view these Reg*
// functions read as well. Its key is the AppId with "_is1" appended (ExpandConstant turns the
// AppId's escaped "{{" into "{"), and "Inno Setup: App Path" holds that installation's {app}.
function IsRegisteredInstallDir(const Dir: String): Boolean;
var
  Registered: String;
begin
  Result := False;
  if RegQueryStringValue(HKEY_LOCAL_MACHINE,
       ExpandConstant('Software\Microsoft\Windows\CurrentVersion\Uninstall\{#SetupSetting("AppId")}_is1'),
       'Inno Setup: App Path', Registered) and (Registered <> '') then
    Result := CompareText(RemoveBackslashUnlessRoot(Registered), RemoveBackslashUnlessRoot(Dir)) = 0;
end;

// An earlier installation of this application - or the lone note-images folder its uninstaller
// leaves behind - is the one kind of non-empty folder Setup may take over. An earlier installation
// is recognised by its uninstall entry (IsRegisteredInstallDir), with its program still in the
// folder. A file name alone proves nothing: whoever can write to the folder can create an empty
// MentorRecorder.Desktop.exe in it. Nor is a bare note-images directory beside planted files
// enough (an attacker could create one to slip past the refusal). This is only a convenience for
// honest users; the folder is protected and swept at ssInstall regardless of what this returns
// (ProtectInstallDirectory).
function HoldsThisApplication(const Dir: String): Boolean;
begin
  Result := (IsRegisteredInstallDir(Dir)
      and (FileExists(AddBackslash(Dir) + '{#AppExe}')
        or FileExists(AddBackslash(Dir) + 'MentorRecorder.Collector.exe')))
    or HoldsOnlyNoteImages(Dir);
end;

// Runs System32's icacls on Target; returns its exit code, or a non-zero Windows error code
// when it could not be started. The absolute path means an icacls.exe found earlier on PATH
// is never run, and in 64-bit install mode Exec reaches the 64-bit System32. Its output goes
// to the Setup log; SW_HIDE so that no console window flashes up for any call.
function RunIcacls(const Target, Args: String): Integer;
var
  ResultCode: Integer;
begin
  ResultCode := -1;
  Log(Format('icacls "%s" %s', [Target, Args]));
  try
    if not ExecAndLogOutput(ExpandConstant('{sys}\icacls.exe'), '"' + Target + '" ' + Args, '',
         SW_HIDE, ewWaitUntilTerminated, ResultCode, nil) then
    begin
      Log('icacls could not be started: ' + SysErrorMessage(ResultCode));
      if ResultCode = 0 then
        ResultCode := -1;
    end;
  except
    Log(GetExceptionMessage);
    ResultCode := -1;
  end;
  Result := ResultCode;
end;

// Writes the ACL of Path to the Setup log (icacls with no arguments only lists it), so the
// log of a real installation shows what was applied. A failure here changes nothing.
procedure LogAcl(const Path: String);
begin
  RunIcacls(Path, '');
end;

// Replaces the DACL of the folder Path with the protected one Sddl describes, through
// SetFileSecurityW. That call changes Path only: unlike icacls, SetNamedSecurityInfo and Inno's
// own [Dirs] Permissions, it does not re-derive the entries of anything already below Path - and
// a file below that is a hard link to a file elsewhere shares that file's security descriptor,
// so propagation would change the other file as well. Files and folders created inside Path
// afterwards still inherit the OICI entries, as Windows applies inheritance on creation. The
// descriptor the converter allocates is always released. Returns 0 on success, otherwise a
// non-zero Windows error code.
function ApplyDacl(const Path, Sddl: String): Integer;
var
  Descriptor: Longint;
begin
  Result := -1;
  Descriptor := 0;
  try
    if ConvertStringSecurityDescriptorToSecurityDescriptorW(Sddl, SddlRevision1, Descriptor, 0) = 0 then
    begin
      Result := DLLGetLastError;
      if Result = 0 then
        Result := -1;
    end
    else
      try
        if SetFileSecurityW(Path, ProtectedDaclInformation, Descriptor) <> 0 then
          Result := 0
        else
        begin
          Result := DLLGetLastError;
          if Result = 0 then
            Result := -1;
        end;
      finally
        LocalFree(Descriptor);
      end;
  except
    Log(GetExceptionMessage);
    Result := -1;
  end;
  if Result = 0 then
    Log(Format('DACL of "%s" set to %s', [Path, Sddl]))
  else
  begin
    if Result > 0 then
      Log(Format('Setting the DACL of "%s" failed: %s', [Path, SysErrorMessage(Result)]))
    else
      Log(Format('Setting the DACL of "%s" failed', [Path]));
  end;
end;

// The DACL of Path in SDDL form, or '' when it cannot be read. It is not the string ApplyDacl was
// given: SetFileSecurityW keeps the protected flag and the entries but not the AI flag, so a DACL
// set from 'D:PAI(...)' reads back as 'D:P(...)'; compare it with IsSameDacl. The caller has
// already refused a reparse point at Path: GetNamedSecurityInfoW would describe its target.
function DaclOf(const Path: String): String;
var
  Owner, Group, Dacl, Sacl, Descriptor, Text: Longint;
  Count: Integer;
begin
  Result := '';
  Descriptor := 0;
  try
    if GetNamedSecurityInfoW(Path, SeFileObject, DaclInformation, Owner, Group, Dacl, Sacl,
         Descriptor) <> 0 then
      Exit;
    try
      Text := 0;
      if ConvertSecurityDescriptorToStringSecurityDescriptorW(Descriptor, SddlRevision1,
           DaclInformation, Text, 0) <> 0 then
        try
          Count := lstrlenW(Text);
          SetLength(Result, Count);
          if Count > 0 then
            lstrcpynW(Result, Text, Count + 1);
        finally
          LocalFree(Text);
        end;
    finally
      LocalFree(Descriptor);
    end;
  except
    Log(GetExceptionMessage);
    Result := '';
  end;
end;

// DaclOf for the uninstaller, line for line, through the uninstallonly imports above.
function UninstallDaclOf(const Path: String): String;
var
  Owner, Group, Dacl, Sacl, Descriptor, Text: Longint;
  Count: Integer;
begin
  Result := '';
  Descriptor := 0;
  try
    if UninstallGetNamedSecurityInfoW(Path, SeFileObject, DaclInformation, Owner, Group, Dacl, Sacl,
         Descriptor) <> 0 then
      Exit;
    try
      Text := 0;
      if UninstallConvertSecurityDescriptorToStringSecurityDescriptorW(Descriptor, SddlRevision1,
           DaclInformation, Text, 0) <> 0 then
        try
          Count := UninstallLstrlenW(Text);
          SetLength(Result, Count);
          if Count > 0 then
            UninstallLstrcpynW(Result, Text, Count + 1);
        finally
          UninstallLocalFree(Text);
        end;
    finally
      UninstallLocalFree(Descriptor);
    end;
  except
    Log(GetExceptionMessage);
    Result := '';
  end;
end;

// A DACL in SDDL form ("D:<flags>(<entry>)...") without its auto-inheritance flags AI and AR. They
// say only how the entries were derived, and SetFileSecurityW does not keep AI (DaclOf), so they
// are left out of the comparison; the protected flag P and every entry, in order, still count.
// '' for anything that is not a DACL.
function DaclWithoutAutoInheritFlags(const Sddl: String): String;
var
  Entries: Integer;
  Flags: String;
begin
  Result := '';
  if Copy(Sddl, 1, 2) <> 'D:' then
    Exit;
  Entries := Pos('(', Sddl);
  if Entries = 0 then
    Entries := Length(Sddl) + 1;
  Flags := Copy(Sddl, 3, Entries - 3);
  StringChangeEx(Flags, 'AI', '', True);
  StringChangeEx(Flags, 'AR', '', True);
  Result := 'D:' + Flags + Copy(Sddl, Entries, Length(Sddl));
end;

// True when the DACL Observed (as DaclOf reads it) is the one Expected describes: both protected or
// both not, and the same entries in the same order.
function IsSameDacl(const Observed, Expected: String): Boolean;
begin
  Result := (Observed <> '') and (DaclWithoutAutoInheritFlags(Observed) <> '')
    and (DaclWithoutAutoInheritFlags(Observed) = DaclWithoutAutoInheritFlags(Expected));
end;

// True for the names [InstallDelete] removes right after ssInstall: every "{app}\*.dll",
// "{app}\qt.conf" and "{app}\qt6.conf". A long name ends in ".dll" exactly when it matches the
// *.dll wildcard, and every comparison ignores case as Windows does, so every name skipped here is
// one that [InstallDelete] deletes. (The wildcard may also match a few more names through their
// short 8.3 forms; StagePreviousPayload uses only long names and keeps unrelated aliases.)
function IsRemovedByInstallDelete(const Name: String): Boolean;
begin
  Result := (CompareText(ExtractFileExt(Name), '.dll') = 0)
    or (CompareText(Name, 'qt.conf') = 0)
    or (CompareText(Name, 'qt6.conf') = 0);
end;

// The number of names (hard links) the file at Path has, or 0 when it cannot be read. Also
// returns the attributes the open handle reports. The handle asks for the attributes only and
// opens a reparse point itself, never what it names. Hard links share one security descriptor,
// so re-owning or re-ACLing a name in {app} that is also a name of a file elsewhere would change
// that other file - Setup acting on someone else's file on an ordinary user's behalf.
function LinkCountOf(const Path: String; var Attributes: Cardinal): Cardinal;
var
  FileHandle: Longint;
  Info: TByHandleFileInformation;
begin
  Result := 0;
  Attributes := 0;
  try
    FileHandle := CreateFileW(Path, LinkProbeAccess, LinkProbeShare, 0, LinkProbeDisposition,
      LinkProbeFlags, 0);
    if FileHandle = -1 then
      Exit;
    try
      if GetFileInformationByHandle(FileHandle, Info) <> 0 then
      begin
        Result := Info.nNumberOfLinks;
        Attributes := Info.dwFileAttributes;
      end;
    finally
      CloseHandle(FileHandle);
    end;
  except
    Log(GetExceptionMessage);
    Result := 0;
  end;
end;

// Make every file sitting directly in Dir administrator-owned and inheriting Dir's ACL.
// Dir's own DACL is set without propagation (ApplyDacl), so a file another account placed here
// before Setup ran keeps its OWNER (an owner can always rewrite its own ACL), its explicit
// grants and its old inherited entries; each top-level file is therefore re-owned and /reset
// (which re-derives that one file's entries from Dir) one by one. Only
// files are touched: directories are left to StagePreviousPayload (which removes the code
// folders without following a link) and to note-images (whose own grant and images must never
// change), so a junction planted in Dir is skipped, never traversed - there is no recursion and
// no /T.
//
// Names that [InstallDelete] removes right afterwards (*.dll, qt.conf, qt6.conf) are skipped: an
// installed folder holds about 250 files directly in {app}, nearly all of them DLLs, and two
// icacls runs each before deleting them anyway would cost some 500 process launches on every
// upgrade. That is sound because those names are deleted, not kept: Setup re-copies our own DLLs
// as new files that inherit the protected ACL. A locked name stops StagePreviousPayload.
//
// Before icacls touches a file, its link count is read: a name that is a reparse point, that has
// more than one hard link, or whose count cannot be read stops Setup and nothing is changed or
// deleted - the user removes that entry and runs Setup again. The skipped names need no such
// check: they are only deleted, and deleting a link removes that name, not the other file.
// Returns '' on success, else the stopping message.
function ProtectTopLevelFiles(const Dir: String): String;
var
  FindRec: TFindRec;
  Target: String;
  Code: Integer;
  Links, Attributes: Cardinal;
begin
  Result := '';
  if FindFirst(AddBackslash(Dir) + '*', FindRec) then
  begin
    try
      repeat
        if ((FindRec.Attributes and FILE_ATTRIBUTE_DIRECTORY) = 0)
          and (not IsRemovedByInstallDelete(FindRec.Name)) then
        begin
          Target := AddBackslash(Dir) + FindRec.Name;
          Links := LinkCountOf(Target, Attributes);
          Log(Format('Link check: "%s" has %d name(s), attributes $%x', [Target, Links, Attributes]));
          if ((FindRec.Attributes and FILE_ATTRIBUTE_REPARSE_POINT) <> 0)
            or ((Attributes and FILE_ATTRIBUTE_REPARSE_POINT) <> 0)
            or (Links <> 1) then
          begin
            Result := FmtMessage(CustomMessage('InstallDirFileIsLink'), [Target]);
            Break;
          end;
          Code := RunIcacls(Target, IcaclsOwnerArgs);
          if Code = 0 then
            Code := RunIcacls(Target, IcaclsResetArgs);
          if Code <> 0 then
          begin
            Result := FmtMessage(CustomMessage('InstallDirProtectFailed'), [Target, IntToStr(Code)]);
            Break;
          end;
        end;
      until not FindNext(FindRec);
    finally
      FindClose(FindRec);
    end;
  end;
end;

// True for a folder Setup may leave in {app}: note-images, and the folders deleted whole before
// [Files] recreates them (ClearedDirectoryNames; StagePreviousPayload, then [InstallDelete]).
// Case is ignored, as by Windows.
function IsKnownTopLevelDirectory(const Name: String): Boolean;
begin
  Result := (CompareText(Name, NoteImagesDirName) = 0)
    or (Pos('|' + Lowercase(Name) + '|', ClearedDirectoryNames) > 0);
end;

// True when Backup is a real folder - not a link - holding the retirement marker, which only a
// committed upgrade writes (MarkUpgradeBackupRetired), never a failed restore. On its own this does
// not show who created the folder; IsLeftoverUpgradeBackup adds that before Setup deletes anything.
function IsMarkedRetiredBackup(const Backup: String): Boolean;
begin
  Result := DirExists(Backup) and (not IsReparsePoint(Backup))
    and (not IsReparsePoint(AddBackslash(Backup) + UpgradeRetiredMarker))
    and FileExists(AddBackslash(Backup) + UpgradeRetiredMarker);
end;

// The message that stops Setup at a backup it does not delete. A backup holding the retirement
// marker and the administrator-only DACL Setup gave it is one whose installation was uninstalled
// before the restart that deletes it: with the uninstall entry gone it is no longer recognised as
// this installation's (IsLeftoverUpgradeBackup) and is left alone, and the user is asked to
// restart, not to keep a folder of superseded files (audit 2026-12-06, M-5). Only such a folder was
// scheduled for deletion at restart (RetireUpgradeBackup); for any other - a failed restore, or a
// marked folder with another DACL - a restart changes nothing, so it gets the "keep the folder"
// message instead of asking for a restart again after every restart (audit 2026-12-06, RV-T7).
function UpgradeBackupStopMessage(const Backup: String): String;
begin
  if IsMarkedRetiredBackup(Backup) and IsSameDacl(DaclOf(Backup), UpgradeBackupSddl) then
    Result := FmtMessage(CustomMessage('UpgradeBackupInUse'), [Backup])
  else
    Result := FmtMessage(CustomMessage('UpgradeBackupRemaining'), [Backup]);
end;

// Qt looks for plugins and QML modules in folders directly inside the application's folder (its
// library paths and its QML import path both include that folder), so a folder there that Setup
// neither clears nor protects could be loaded into every user's program - for example a QtQuick
// or platformthemes folder an ordinary user created before Setup ran, which keeps the owner and
// ACL its creator gave it. Setup stops on the first folder in Dir that is not a known one
// (IsKnownTopLevelDirectory) - a link to a folder included - and leaves it alone rather than
// guess what is safe to delete; the user removes or moves it and runs Setup again. It runs once
// Dir's protected DACL is in place, when no ordinary user can add another entry to Dir. Returns
// '' when there is no such folder, else the stopping message.
function RefuseUnknownTopLevelDirectories(const Dir: String): String;
var
  FindRec: TFindRec;
begin
  Result := '';
  if FindFirst(AddBackslash(Dir) + '*', FindRec) then
  begin
    try
      repeat
        if ((FindRec.Attributes and FILE_ATTRIBUTE_DIRECTORY) <> 0)
          and (FindRec.Name <> '.') and (FindRec.Name <> '..')
          and (not IsKnownTopLevelDirectory(FindRec.Name)) then
        begin
          if CompareText(FindRec.Name, UpgradeBackupName) = 0 then
            Result := UpgradeBackupStopMessage(AddBackslash(Dir) + FindRec.Name)
          else
            Result := FmtMessage(CustomMessage('InstallDirUnknownFolder'), [AddBackslash(Dir) + FindRec.Name]);
          Break;
        end;
      until not FindNext(FindRec);
    finally
      FindClose(FindRec);
    end;
  end;
end;

// True for a folder name [InstallDelete] removes whole (ClearedDirectoryNames). Case is ignored,
// as by Windows; no file name can contain the bar that separates the names.
function IsClearedDirectoryName(const Name: String): Boolean;
begin
  Result := Pos('|' + Lowercase(Name) + '|', ClearedDirectoryNames) > 0;
end;

// Besides whole code folders and loose DLLs, save precisely the loose files this build
// overwrites. Unrelated files and Inno's own uninstaller/log remain where they are.
function IsUpgradeFile(const Name: String): Boolean;
begin
  Result := IsRemovedByInstallDelete(Name)
    or (CompareText(Name, '{#AppExe}.manifest') = 0)
    or (CompareText(Name, 'installer-language.ini') = 0);
#define PayloadHandle
#define PayloadMatch
#sub IncludeLooseFile
  #define LooseName FindGetFileName(PayloadHandle)
  #if LowerCase(ExtractFileExt(LooseName)) != ".dll"
  if CompareText(Name, '{#StringChange(LooseName, "'", "''")}') = 0 then Result := True;
  #endif
#endsub
#for {PayloadHandle = PayloadMatch = FindFirst(AddBackslash(StageDir) + "*", faAnyFile & ~faDirectory); PayloadMatch; PayloadMatch = FindNext(PayloadHandle)} IncludeLooseFile
#if PayloadHandle
  #expr FindClose(PayloadHandle)
#endif
end;

procedure ArmUpgradeBackup;
begin
  BackupArmed := True;
end;

// Inno also expands [InstallDelete] names while checking for files in use. Only the
// BeforeInstall hook arms this operation. An exception from the name expansion aborts
// PerformInstall, including /VERYSILENT /NOCANCEL, before [InstallDelete] can remove files.
function StagePreviousPayload(Param: String): String;
var
  Dir, Backup, Target: String;
  FindRec: TFindRec;
  I: Integer;
begin
  Dir := ExpandConstant('{app}');
  Result := Dir;
  if not BackupArmed then Exit;
  BackupArmed := False;
  UpgradeNames := TStringList.Create;
  // ProtectInstallDirectory has already created note-images, so an unreadable listing
  // cannot represent an empty destination.
  if not FindFirst(AddBackslash(Dir) + '*', FindRec) then
    RaiseException(FmtMessage(CustomMessage('UpgradeMoveFailed'), [Dir]));
  try
    repeat
      // The old cleared path may be a file, a directory or a reparse point.
      if IsClearedDirectoryName(FindRec.Name) or
        (((FindRec.Attributes and FILE_ATTRIBUTE_DIRECTORY) = 0) and IsUpgradeFile(FindRec.Name)) then
        UpgradeNames.Add(FindRec.Name);
    until not FindNext(FindRec);
  finally
    FindClose(FindRec);
  end;
  if UpgradeNames.Count = 0 then
  begin
    BackupStaged := True;
    Exit;
  end;
  Backup := AddBackslash(Dir) + UpgradeBackupName;
  // The directory was checked for foreign folders at ssInstall and is now protected.
  // Never reuse a pre-existing backup or follow an object at its path.
  if not CreateDir(Backup) then RaiseException(FmtMessage(CustomMessage('UpgradeMoveFailed'), [Backup]));
  UpgradeBackup := Backup;
  if ApplyDacl(Backup, UpgradeBackupSddl) <> 0 then
    RaiseException(FmtMessage(CustomMessage('UpgradeMoveFailed'), [Backup]));
  for I := 0 to UpgradeNames.Count - 1 do
  begin
    Target := AddBackslash(Dir) + UpgradeNames[I];
    if not RenameFile(Target, AddBackslash(Backup) + UpgradeNames[I]) then
      RaiseException(FmtMessage(CustomMessage('UpgradeMoveFailed'), [Target]));
    MovedCount := I + 1;
  end;
  BackupStaged := True;
end;

// Before installation, Inno enumerates its file patterns for Restart Manager.
// During installation, the transaction has already selected and moved exact long names.
function RegisterUpgradeTargets: Boolean;
begin
  Result := not BackupStaged;
end;

// Elevated Setup only: register Path for deletion when Windows next starts. No new name is given
// (lpNewFileName is NULL, passed as 0).
function MoveFileExW(lpExistingFileName: String; lpNewFileName: Longint; dwFlags: Cardinal): Longint;
  external 'MoveFileExW@kernel32.dll stdcall setuponly';

procedure DeleteAtRestart(const Path: String);
begin
  if MoveFileExW(Path, 0, MoveFileDelayUntilReboot) = 0 then
    Log('Could not schedule removal at restart: ' + Path + ' (' + SysErrorMessage(DLLGetLastError) + ')')
  else
    Log('Removal scheduled at restart: ' + Path);
end;

// Schedules everything left below Dir, then Dir itself, for deletion at restart, children before
// their folder so each folder is empty by its turn. A link (junction or symbolic link) is removed
// as a link at once - RemoveDir or DeleteFile on a reparse point removes the link, never what it
// names - and scheduled only if that fails; nothing behind a link is ever listed or touched.
procedure ScheduleRemovalAtRestart(const Dir: String);
var
  FindRec, Probe: TFindRec;
  Entry: String;
begin
  if FindFirst(AddBackslash(Dir) + '*', FindRec) then
  begin
    try
      repeat
        if (FindRec.Name <> '.') and (FindRec.Name <> '..') then
        begin
          Entry := AddBackslash(Dir) + FindRec.Name;
          if (FindRec.Attributes and FILE_ATTRIBUTE_REPARSE_POINT) <> 0 then
          begin
            if (FindRec.Attributes and FILE_ATTRIBUTE_DIRECTORY) <> 0 then
              RemoveDir(Entry)
            else
              DeleteFile(Entry);
            if FindFirst(Entry, Probe) then
            begin
              FindClose(Probe);
              DeleteAtRestart(Entry);
            end;
          end
          else if (FindRec.Attributes and FILE_ATTRIBUTE_DIRECTORY) <> 0 then
            ScheduleRemovalAtRestart(Entry)
          else
            DeleteAtRestart(Entry);
        end;
      until not FindNext(FindRec);
    finally
      FindClose(FindRec);
    end;
  end;
  DeleteAtRestart(Dir);
end;

// Writes the marker that tells the next Setup the backup holds superseded files only.
procedure MarkUpgradeBackupRetired(const Backup: String);
begin
  if not SaveStringToFile(AddBackslash(Backup) + UpgradeRetiredMarker, '', False) then
    Log('Could not mark ' + Backup + ' as retired');
end;

// After a committed upgrade the backup holds only superseded files. When some cannot be deleted
// yet (an old module is still mapped, for instance by a copy left running on the Restart Manager
// page), the folder is marked as retired and scheduled for deletion at restart. The user is not
// asked to do anything: the next Setup also deletes a retired backup (RemoveLeftoverUpgradeBackup).
procedure RetireUpgradeBackup(const Backup: String);
begin
  Log('Superseded files remain at ' + Backup + '; they are removed at restart or by the next Setup');
  MarkUpgradeBackupRetired(Backup);
  ScheduleRemovalAtRestart(Backup);
end;

// True when Dir\.mr-upgrade-previous is a backup this installer retired after a committed upgrade:
// Dir is the folder this application's uninstall entry names (written under HKLM by an elevated
// Setup), the backup carries exactly the administrator-only DACL StagePreviousPayload gave it, so
// no ordinary user created or changed it, and it is a real folder holding the retirement marker
// (IsMarkedRetiredBackup).
function IsLeftoverUpgradeBackup(const Dir: String): Boolean;
var
  Backup: String;
begin
  Backup := AddBackslash(Dir) + UpgradeBackupName;
  Result := IsRegisteredInstallDir(Dir)
    and IsMarkedRetiredBackup(Backup)
    and IsSameDacl(DaclOf(Backup), UpgradeBackupSddl);
end;

// Deletes a retired backup; True when nothing is left of it. DelTree deletes in listing order,
// where the marker's name comes first: when a file still in use stops it, the marker is already
// gone. It is put back so the folder is still recognised as a retired backup, not a failed restore,
// by the Setup the user runs after restarting.
function DeleteRetiredBackup(const Backup: String): Boolean;
begin
  DelTree(Backup, True, True, True);
  Result := not (DirExists(Backup) or FileExists(Backup));
  if (not Result) and DirExists(Backup) then
    MarkUpgradeBackupRetired(Backup);
end;

// Deletes a retired backup left by the previous Setup (IsLeftoverUpgradeBackup), so this upgrade
// can stage into a new one. Anything else at that name is left for RefuseUnknownTopLevelDirectories
// to refuse. Returns '' when there is nothing left in the way, else the stopping message: the old
// files are still in use and are deleted at restart (scheduled when they were retired).
function RemoveLeftoverUpgradeBackup(const Dir: String): String;
var
  Backup: String;
begin
  Result := '';
  Backup := AddBackslash(Dir) + UpgradeBackupName;
  if not IsLeftoverUpgradeBackup(Dir) then
    Exit;
  Log('Removing the retired backup of an earlier upgrade: ' + Backup);
  if not DeleteRetiredBackup(Backup) then
    Result := FmtMessage(CustomMessage('UpgradeBackupInUse'), [Backup]);
end;

// Inno has finished its own rollback before DeinitializeSetup. A name may remain, for
// instance a directory that was not empty during rollback. Only remove a replacement for
// an entry actually moved by this transaction. A failed restore keeps its original in Backup,
// and only that case asks the user to keep the folder. After a commit the backup holds
// superseded files only: what cannot be deleted now is retired silently (RetireUpgradeBackup).
procedure DeinitializeSetup;
var
  I: Integer;
  Target, Saved: String;
  FindRec: TFindRec;
  DirectoryEntry, Recovered: Boolean;
begin
  if UpgradeBackup <> '' then
  begin
    if UpgradeCommitted then
    begin
      Recovered := True;
      if (not DelTree(UpgradeBackup, True, True, True)) and DirExists(UpgradeBackup) then
        RetireUpgradeBackup(UpgradeBackup);
    end
    else begin
      Recovered := True;
      for I := MovedCount - 1 downto 0 do
      begin
        Target := AddBackslash(ExtractFileDir(UpgradeBackup)) + UpgradeNames[I];
        Saved := AddBackslash(UpgradeBackup) + UpgradeNames[I];
        if BackupStaged and FindFirst(Target, FindRec) then
        begin
          DirectoryEntry := (FindRec.Attributes and FILE_ATTRIBUTE_DIRECTORY) <> 0;
          FindClose(FindRec);
          if DirectoryEntry then DelTree(Target, True, True, True)
          else DeleteFile(Target);
        end;
        if not RenameFile(Saved, Target) then
        begin
          Log('Unable to restore: ' + Saved + ' -> ' + Target);
          Recovered := False;
        end;
      end;
      if Recovered then Recovered := RemoveDir(UpgradeBackup);
    end;
    if not Recovered then
    begin
      Log('Previous installation files remain at ' + UpgradeBackup);
      SuppressibleMsgBox(FmtMessage(CustomMessage('UpgradeBackupRemaining'), [UpgradeBackup]), mbError, MB_OK, IDOK);
    end;
  end;
  if UpgradeNames <> nil then UpgradeNames.Free;
end;

// The install folder must not be writable by ordinary users: Setup and the uninstaller run
// elevated, every account runs the executables, and the bundled protocol profiles outrank
// the user-writable local ones because they sit here (docs/privacy-boundary.md). Program
// Files gives that for free; a folder on a data drive such as D:\ inherits the drive root's
// ACL, which commonly lets every user modify everything below it. So, at ssInstall - before
// [InstallDelete], [Dirs] and [Files] run ("Installation Order" in the Inno Setup help):
//   0. refuse a drive root: it has no parent whose ACL we could trust and cannot be protected;
//   1. refuse a folder that is a link: everything below would land where it points;
//   2. make Administrators the owner (icacls /setowner, which sets the owner of Dir alone - an
//      owner is never inherited): an owner can always rewrite the ACL, and a folder created
//      before Setup ran may belong to an ordinary user;
//   3. replace Dir's DACL with a protected one - Administrators and SYSTEM full control, Users
//      read and execute, inheritable - through ApplyDacl (SetFileSecurityW), which changes Dir
//      only. No ACL change Setup makes may reach a file that is merely hard-linked into the
//      folder, and a propagating call (icacls, SetNamedSecurityInfo) would rewrite the shared
//      descriptor of such a file. From here on no ordinary user can create, delete or rename
//      entries in Dir;
//   4. re-check, now that the protected ACL is in place, that Dir is still a real directory
//      and not a link: a swap between the earlier checks and here (its parent may let users
//      rename it - see docs) would otherwise go unnoticed;
//   4a. delete a backup the previous Setup retired after a committed upgrade
//      (RemoveLeftoverUpgradeBackup; stop if its files are still in use), then
//      stop on any folder in Dir that is neither note-images nor one [InstallDelete] removes
//      (RefuseUnknownTopLevelDirectories): Qt may load code from a folder there, and nothing
//      below Dir is re-protected. Checked now, when no ordinary user can add an entry to Dir any
//      more, and before anything below Dir is changed;
//   5. note-images: refuse it if it is a link, create it if it is missing, then give it its own
//      protected DACL in which Users may also modify - again through ApplyDacl, so the images
//      already inside keep the ACLs they were created with and are never touched;
//   6. re-own and reset every file already sitting directly in Dir, so one an ordinary user
//      placed here before Setup ran cannot keep its owner or an explicit grant - except the
//      *.dll, qt.conf and qt6.conf names [InstallDelete] deletes next; a file that is a link
//      (reparse point or extra hard link), or whose link count cannot be read, stops Setup
//      instead (ProtectTopLevelFiles);
//   7. write the resulting ACLs of Dir and note-images to the Setup log.
// StagePreviousPayload runs later, when Restart Manager has closed applications. Its
// same-volume renames move old modules out of all executable and plugin search paths.
// A locked name stops this install. DeinitializeSetup restores moved names after an
// unsuccessful run. On success the replacements inherit the protected installation ACL.
// The uninstaller and its log stay under Inno's control. ProtectTopLevelFiles hardens
// both before Inno reopens the log in place or replaces its executable.
//   - retained top-level files: step 6;
//   - note-images and the images in it: step 5;
//   - any other folder in Dir, neither note-images nor listed in [InstallDelete], would keep the
//     owner and ACL it had, and Qt may load plugins and QML modules from a folder directly in the
//     application's folder; step 4a stops Setup on such a folder instead of installing beside it.
//
// To check on a real installation (Get-Acl, or icacls, on each path; the Setup log also lists
// {app} and note-images) - a fresh install to D:\, an upgrade over 1.5.0, and Program Files:
//   {app}                            protected; Administrators F, SYSTEM F, Users RX, each
//                                    (OI)(CI); owner Administrators
//   {app}\*.exe, {app}\unins000.exe  inherited entries only; no write right for Users,
//   {app}\unins000.dat               Authenticated Users or Everyone; owner Administrators
//   {app}\*.dll, loose top-level     a planted one is gone ([InstallDelete]); ours are
//                                    inherited entries only, owner Administrators
//   {app}\qt.conf, {app}\qt6.conf    a planted one is gone ([InstallDelete]); none is shipped -
//                                    with QT_DEBUG_PLUGINS=1 the Desktop loads plugins from {app}
//   {app}\qml\... and plugin folders inherited entries only (recreated by Setup)
//   {app}\note-images                protected; Administrators F, SYSTEM F, Users M, each
//                                    (OI)(CI); no other entry
//   a folder such as {app}\QtQuick   created before Setup ran: Setup stops at ssInstall and
//                                    names it; note-images and the files are left unchanged
//   an entry held without rename    Setup stops before copying, names the entry, and puts
//     sharing                       earlier entries back when it exits.
function ProtectInstallDirectory(const Dir: String): String;
var
  Code: Integer;
  Images: String;
begin
  Result := '';
  if IsDriveRoot(Dir) then
  begin
    Result := FmtMessage(CustomMessage('InstallDirIsDriveRoot'), [Dir]);
    Exit;
  end;
  // A link is never created over, even one whose target is gone.
  if (not IsReparsePoint(Dir)) and (not DirExists(Dir)) then
    ForceDirectories(Dir);
  if IsReparsePoint(Dir) then
  begin
    Result := FmtMessage(CustomMessage('InstallDirIsLink'), [Dir]);
    Exit;
  end;
  if not DirExists(Dir) then
  begin
    Result := FmtMessage(CustomMessage('InstallDirCreateFailed'), [Dir]);
    Exit;
  end;

  Code := RunIcacls(Dir, IcaclsOwnerArgs);
  if Code = 0 then
    Code := ApplyDacl(Dir, AppDirSddl);
  if Code <> 0 then
  begin
    Result := FmtMessage(CustomMessage('InstallDirProtectFailed'), [Dir, IntToStr(Code)]);
    Exit;
  end;

  // Re-verify after protecting: if Dir was swapped for a link since the checks above, stop
  // before [Files] writes anything through it (RedirectionGuard also blocks the traversal).
  if IsReparsePoint(Dir) then
  begin
    Result := FmtMessage(CustomMessage('InstallDirIsLink'), [Dir]);
    Exit;
  end;
  if not DirExists(Dir) then
  begin
    Result := FmtMessage(CustomMessage('InstallDirCreateFailed'), [Dir]);
    Exit;
  end;

  // Step 4a: a backup the previous Setup retired after its commit is deleted first (re-checked
  // now that no ordinary user can change Dir); a folder Setup would neither clear nor protect -
  // including a backup that is not a retired one - stops Setup here.
  Result := RemoveLeftoverUpgradeBackup(Dir);
  if Result <> '' then
    Exit;
  Result := RefuseUnknownTopLevelDirectories(Dir);
  if Result <> '' then
    Exit;

  // note-images: a link is refused before anything is granted; a missing folder is created
  // here (by Setup, inside the now protected Dir) so that its grant is set by ApplyDacl rather
  // than by [Dirs].
  Images := AddBackslash(Dir) + NoteImagesDirName;
  if IsReparsePoint(Images) then
  begin
    Result := FmtMessage(CustomMessage('NoteImagesIsLink'), [Images]);
    Exit;
  end;
  if not DirExists(Images) then
    CreateDir(Images);
  if IsReparsePoint(Images) or (not DirExists(Images)) then
  begin
    Result := FmtMessage(CustomMessage('InstallDirCreateFailed'), [Images]);
    Exit;
  end;
  // Administrators own the folder (the call changes the folder alone, nothing below it): an
  // ordinary user who created it before Setup ran would otherwise stay its owner, and an owner
  // can rewrite the grant.
  Code := RunIcacls(Images, IcaclsOwnerArgs);
  if Code = 0 then
    Code := ApplyDacl(Images, NoteImagesSddl);
  if Code <> 0 then
  begin
    Result := FmtMessage(CustomMessage('NoteImagesGrantFailed'), [Images, IntToStr(Code)]);
    Exit;
  end;

  Result := ProtectTopLevelFiles(Dir);
  LogAcl(Dir);
  LogAcl(Images);
end;

function NpcapInstalled: Boolean;
begin
  Result := FileExists(ExpandConstant('{sys}\Npcap\wpcap.dll'))
    or RegKeyExists(HKLM, 'SOFTWARE\Npcap')
    or RegKeyExists(HKLM, 'SOFTWARE\WOW6432Node\Npcap');
end;

function OnDownloadProgress(const Url, FileName: String; const Progress, ProgressMax: Int64): Boolean;
begin
  if ProgressMax <> 0 then
    Log(Format('Npcap download: %d of %d bytes', [Progress, ProgressMax]));
  Result := True;
end;

{ Minimum requirements, checked before any page is shown. Each refusal names the
  requirement that is not met; each warning says what will not work and continues. }
function SelectedApplicationLanguage(Param: String): String;
begin
  if ActiveLanguage = 'chinesetraditional' then
    Result := 'zh-TW'
  else if ActiveLanguage = 'english' then
    Result := 'en'
  else if ActiveLanguage = 'japanese' then
    Result := 'ja'
  else
    Result := 'zh-CN';
end;

function InitializeSetup(): Boolean;
var
  Version: TWindowsVersion;
  Build: String;
begin
  Result := True;
  GetWindowsVersionEx(Version);
  Build := Format('%d.%d.%d', [Version.Major, Version.Minor, Version.Build]);
  Log(Format('System check: Windows %s, ARM64=%d', [Build, Ord(IsArm64)]));

  { Qt 6.12 and the .NET 8 runtime: Windows 10 version 1809 (build 17763) or later. }
  if (Version.Major < 10) or ((Version.Major = 10) and (Version.Build < {#MinWindowsBuild})) then
  begin
    SuppressibleMsgBox(FmtMessage(CustomMessage('WindowsTooOld'), [Build]), mbCriticalError, MB_OK, IDOK);
    Result := False;
    exit;
  end;

  { An x64 build on Windows on ARM: Windows 11 emulates it, Windows 10 does not. }
  if IsArm64 then
  begin
    if Version.Build < 22000 then
    begin
      SuppressibleMsgBox(CustomMessage('Arm64Windows10'), mbCriticalError, MB_OK, IDOK);
      Result := False;
      exit;
    end;
    SuppressibleMsgBox(CustomMessage('Arm64Notice'), mbInformation, MB_OK, IDOK);
  end;

  { Windows "N" editions ship without Media Foundation, which QSoundEffect and the
    text-to-speech backend play through; recording works, announcements stay silent. }
  if not FileExists(ExpandConstant('{sys}\mfplat.dll')) then
    SuppressibleMsgBox(CustomMessage('MediaFoundationMissing'), mbInformation, MB_OK, IDOK);
end;

procedure InitializeWizard;
begin
  NpcapPage := CreateOutputMsgPage(wpSelectTasks,
    CustomMessage('NpcapPageTitle'), CustomMessage('NpcapPageSubtitle'), CustomMessage('NpcapPageText'));
  DownloadPage := CreateDownloadPage(SetupMessage(msgWizardPreparing), SetupMessage(msgPreparingDesc), @OnDownloadProgress); // BOUNDARY-ALLOW(NET-009): the pinned, SHA-256 checked Npcap download; Npcap's licence forbids bundling it
  NpcapHandled := False;
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := False;
  if PageID = NpcapPage.ID then
    Result := NpcapInstalled;
end;

procedure RunNpcapInstaller;
var
  ResultCode: Integer;
  Installer: String;
begin
  Installer := ExpandConstant('{tmp}\npcap-{#NpcapVersion}.exe');
  DownloadPage.Clear;
  DownloadPage.Add('{#NpcapUrl}', 'npcap-{#NpcapVersion}.exe', '{#NpcapSha256}');
  DownloadPage.Show;
  try
    try
      DownloadPage.Download;
    except
      MsgBox(FmtMessage(CustomMessage('NpcapDownloadFailed'), [GetExceptionMessage]), mbError, MB_OK);
      Exit;
    end;
  finally
    DownloadPage.Hide;
  end;

  // The free edition of Npcap has no silent mode; the user completes its wizard.
  if not Exec(Installer, '', '', SW_SHOW, ewWaitUntilTerminated, ResultCode) then
    Log('Npcap installer could not be started')
  else
    Log(Format('Npcap installer exited with code %d', [ResultCode]));
end;

// Which profile holds the recorded data.
//
// PrivilegesRequired=admin means Setup runs elevated, and when UAC was satisfied with a
// *different* administrator account every {user...} constant - {localappdata} included -
// points at that administrator's profile rather than at the profile of the person who
// will actually use the application. The uninstaller would then offer to delete a
// directory nobody has, and leave the real records in place. So ask the original,
// unelevated user for its own %LOCALAPPDATA% at install time and record the answer.
//
// The answer travels through C:\Users\Public\Documents ({commondocs}) because that is
// the one directory both sides can reach: {tmp} lives under the elevated profile and the
// original user may have no access to it.
function OriginalUserLocalAppData: String;
var
  Marker: String;
  ResultCode: Integer;
  Lines: TArrayOfString;
begin
  Result := '';
  // {commondocs} is writable by every account on the machine, so the name is randomised:
  // a file planted there ahead of Setup must not be mistaken for the original user's
  // answer. Even so, the answer is only ever used to *name a directory in a prompt* -
  // nothing is deleted until the person running the uninstaller reads that path and
  // answers Yes.
  Marker := ExpandConstant('{commondocs}\MentorRecorder-setup-' +
    IntToStr(Random(100000000)) + '.txt');
  DeleteFile(Marker);
  if ExecAsOriginalUser(ExpandConstant('{cmd}'), '/C >"' + Marker + '" echo %LOCALAPPDATA%',
       ExpandConstant('{commondocs}'), SW_HIDE, ewWaitUntilTerminated, ResultCode) then
  begin
    if LoadStringsFromFile(Marker, Lines) and (GetArrayLength(Lines) > 0) then
      Result := Trim(Lines[0]);
  end;
  DeleteFile(Marker);

  // cmd echoes the name back verbatim when the variable does not exist; an answer
  // without a path separator, or one that is not a directory, is no answer at all.
  if (Pos('\', Result) = 0) or (not DirExists(Result)) then
    Result := '';
end;

// The new Collector checks the old tree against its embedded inventory. This
// runs only after commit, while the previous payload is still in the protected
// backup. Neither the old Collector nor the old OCR executable is launched.
procedure ReuseVerifiedOcr;
var
  Saved, Target, Dir: String;
  Code: Integer;
begin
  if (UpgradeBackup = '') or (not BackupStaged) then Exit;
  Saved := AddBackslash(UpgradeBackup) + 'ocr';
  Dir := ExpandConstant('{app}');
  Target := AddBackslash(Dir) + 'ocr';
  if not DirExists(Saved) then Exit;
  if not Exec(AddBackslash(Dir) + 'MentorRecorder.Collector.exe',
      '--ocr-component verify-legacy "' + Saved + '"', Dir, SW_HIDE, ewWaitUntilTerminated, Code) then Exit;
  if Code <> 0 then Exit;
  if RenameFile(Saved, Target) then
    Log('Reused verified offline OCR component.')
  else
    Log('OCR component could not be restored. It remains available on demand.');
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  DataRoot: String;
  Failure: String;
begin
  if CurStep = ssInstall then
  begin
    // Before anything is written; see ProtectInstallDirectory. Abort from ssInstall ends
    // Setup ("Abort" in the Inno Setup help), and nothing has been installed yet. The old code
    // folders are cleared later, from the first [InstallDelete] entry (StagePreviousPayload),
    // because Setup closes the running application only after this step.
    Failure := ProtectInstallDirectory(ExpandConstant('{app}'));
    if Failure <> '' then
    begin
      Log('Install folder not protected: ' + Failure);
      SuppressibleMsgBox(Failure, mbCriticalError, MB_OK, IDOK);
      Abort;
    end;
  end;

  if CurStep = ssPostInstall then
  begin
    UpgradeCommitted := True;
    ReuseVerifiedOcr;
    DataRoot := OriginalUserLocalAppData;
    if DataRoot = '' then
      DataRoot := ExpandConstant('{localappdata}');
    Log('Recorded data root: ' + DataRoot);
    // HKLM, not HKCU: the uninstaller is elevated too and would read the wrong hive.
    RegWriteStringValue(HKEY_LOCAL_MACHINE, UserDataRegKey, UserDataRegValue, DataRoot);
  end;
end;

function InitializeUninstall: Boolean;
begin
  Result := True;
  // Read it now: the value is removed further down, once it has been used.
  if not RegQueryStringValue(HKEY_LOCAL_MACHINE, UserDataRegKey, UserDataRegValue,
       UninstallUserDataDir) then
    UninstallUserDataDir := '';
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  Dir: String;
begin
  Result := True;
  if CurPageID = wpSelectDir then
  begin
    // ProtectInstallDirectory will make the chosen folder modifiable by administrators only.
    // A drive root, a link, or a folder that already holds someone's other files is refused
    // here, while another folder can still be chosen; an earlier installation of this
    // application is not. These same refusals are enforced again at ssInstall, so a silent
    // install that never shows this page is covered too.
    Dir := WizardDirValue;
    if IsDriveRoot(Dir) then
    begin
      SuppressibleMsgBox(FmtMessage(CustomMessage('InstallDirIsDriveRoot'), [Dir]), mbError, MB_OK, IDOK);
      Result := False;
    end
    else if IsReparsePoint(Dir) then
    begin
      SuppressibleMsgBox(FmtMessage(CustomMessage('InstallDirIsLink'), [Dir]), mbError, MB_OK, IDOK);
      Result := False;
    end
    else if DirExists(AddBackslash(Dir) + UpgradeBackupName) and (not IsLeftoverUpgradeBackup(Dir)) then
    begin
      SuppressibleMsgBox(UpgradeBackupStopMessage(AddBackslash(Dir) + UpgradeBackupName), mbError, MB_OK, IDOK);
      Result := False;
    end
    else if DirExists(Dir) and DirectoryHasEntries(Dir) and (not HoldsThisApplication(Dir)) then
    begin
      SuppressibleMsgBox(FmtMessage(CustomMessage('InstallDirNotEmpty'), [Dir]), mbError, MB_OK, IDOK);
      Result := False;
    end;
  end;
  if (CurPageID = wpReady) and (not NpcapHandled) and (not NpcapInstalled) then
  begin
    NpcapHandled := True;
    RunNpcapInstaller;
    if not NpcapInstalled then
      MsgBox(CustomMessage('NpcapStillMissing'), mbInformation, MB_OK);
  end;
end;

// True when Command, the data of the login entry, starts the Desktop of the installation in Dir:
// it begins with that program's full path in double quotes, the form every version of the Desktop
// writes (the path, then the start-up argument if any). Case is ignored, as by Windows. A command
// that names another folder - another copy, a development build - or that is not in that form is
// not this installation's and is left alone.
function RunCommandStartsThisInstallation(const Command, Dir: String): Boolean;
var
  Expected: String;
begin
  Expected := '"' + AddBackslash(Dir) + '{#AppExe}' + '"';
  Result := CompareText(Copy(TrimLeft(Command), 1, Length(Expected)), Expected) = 0;
end;

// Removes the login entry when it starts this installation's Desktop, which is about to be
// deleted: otherwise Windows tries the missing program at every sign-in, and an account that
// later recreates the folder (once the note-images left behind are deleted) would have its own
// program started in this user's session. HKEY_CURRENT_USER here is the registry of the account
// the uninstaller runs as - the person who installed and uses the application in the usual case,
// an administrator confirming the UAC prompt. An entry in another account's registry, including the
// user's own when the uninstaller was elevated with another administrator's password, is out of
// reach and stays. The 开机启动 setting is kept with the rest of the data, so a later installation
// registers itself again when it starts with that setting on.
procedure RemoveLoginEntry(const Dir: String);
var
  Command: String;
begin
  if RegQueryStringValue(HKEY_CURRENT_USER, RunKey, RunValueName, Command) then
    if RunCommandStartsThisInstallation(Command, Dir) then
    begin
      if RegDeleteValue(HKEY_CURRENT_USER, RunKey, RunValueName) then
        Log('Removed the login entry: ' + Command)
      else
        Log('Could not remove the login entry: ' + Command);
    end;
end;

// A backup the last Setup retired after a committed upgrade (IsMarkedRetiredBackup) holds superseded
// files only. Once the uninstall entry is gone, the next Setup can no longer tell it belongs to this
// installation (IsLeftoverUpgradeBackup) and stops on it, so a reinstall into this folder before the
// restart that deletes it would fail (audit 2026-12-06, M-5). The uninstaller deletes it instead;
// what is still in use stays, marked, until that restart. Like the next Setup, it deletes the folder
// only when it also carries the administrator-only DACL Setup gave it (UninstallDaclOf, IsSameDacl),
// so no ordinary user created or changed it (audit 2026-12-06, RV-T7). The uninstall entry is not
// consulted: the uninstaller runs from this installation's own folder. A backup without the marker
// is what a failed restore left, and is kept, as is a marked folder with another DACL.
procedure RemoveRetiredBackupOnUninstall(const Dir: String);
var
  Backup: String;
begin
  Backup := AddBackslash(Dir) + UpgradeBackupName;
  if not IsMarkedRetiredBackup(Backup) then
    Exit;
  if not IsSameDacl(UninstallDaclOf(Backup), UpgradeBackupSddl) then
  begin
    Log('Kept ' + Backup + ': its DACL is not the one Setup gives a backup');
    Exit;
  end;
  Log('Removing the retired backup of an earlier upgrade: ' + Backup);
  if not DeleteRetiredBackup(Backup) then
    Log('Superseded files remain at ' + Backup + '; they are removed at restart');
end;

// The path Path leads to once every junction, symbolic link and mount point on the way is followed and every short
// name or other name of the volume is replaced by its long DOS form ('\\?\D:\...', GetFinalPathNameByHandleW), or ''
// when it cannot be opened or read. Uninstaller only, like UninstallDaclOf.
function FinalPathOf(const Path: String): String;
var
  FileHandle: Longint;
  Count: Cardinal;
begin
  Result := '';
  try
    FileHandle := UninstallCreateFileW(Path, LinkProbeAccess, LinkProbeShare, 0, LinkProbeDisposition,
      FinalPathFlags, 0);
    if FileHandle = -1 then
      Exit;
    try
      SetLength(Result, FinalPathCapacity);
      Count := UninstallGetFinalPathNameByHandleW(FileHandle, Result, FinalPathCapacity, 0);
      if (Count = 0) or (Count >= FinalPathCapacity) then
        Result := ''
      else
        SetLength(Result, Count);
    finally
      UninstallCloseHandle(FileHandle);
    end;
  except
    Log(GetExceptionMessage);
    Result := '';
  end;
end;

// True when Inside is the folder Outer or lies anywhere below it, by name: letter case aside (ASCII, as Lowercase
// folds it), and never by a common prefix alone (D:\MentorRecorder2 is not inside D:\MentorRecorder).
function IsSameOrInside(const Inside, Outer: String): Boolean;
begin
  Result := Pos(Lowercase(AddBackslash(Outer)), Lowercase(AddBackslash(Inside))) = 1;
end;

// True when Path or any folder above it is a junction, symbolic link or mount point.
function HasReparsePointOnPath(const Path: String): Boolean;
var
  Current, Parent: String;
begin
  Result := False;
  Current := RemoveBackslashUnlessRoot(ExpandFileName(Path));
  while not Result do
  begin
    Result := IsReparsePoint(Current);
    Parent := ExtractFileDir(Current);
    if (Parent = '') or (Length(Parent) >= Length(Current)) then
      Break;
    Current := Parent;
  end;
end;

// True when DataDir may be offered for deletion: a real folder with no link on the way to it, that is neither the
// installation folder nor a folder around or inside it, by name or by where the two lead. DataDir is the installing
// user's %LOCALAPPDATA% plus \MentorRecorder (OriginalUserLocalAppData), and that user can set the variable to
// anything: set to D:, it named D:\MentorRecorder - the default installation folder, note images included - and the
// elevated uninstaller offered to delete it. Compared by name only, the same folder could still be named another way -
// a short name (D:\PROGRA~1), '\\?\D:\...' or the volume's GUID name - or reached through a junction above DataDir
// (review 2026-12-16, CR S4). RedirectionGuard=yes already keeps the uninstaller from following a link an unelevated
// process made, where Windows has it (Windows 11, Windows 10 22H2); the links are refused here for the Windows 10
// builds before it, and the names are compared where they really lead. What is offered is still only offered: the
// prompt names DataDir and defaults to No.
function IsRemovableUserDataDir(const DataDir, AppDir: String): Boolean;
var
  Data, App: String;
begin
  Result := False;
  if (not DirExists(DataDir)) or HasReparsePointOnPath(DataDir) then
    Exit;
  Data := ExpandFileName(DataDir);
  App := ExpandFileName(AppDir);
  if IsSameOrInside(Data, App) or IsSameOrInside(App, Data) then
    Exit;
  // Where they lead. A data folder that cannot be resolved is not offered; an installation folder that is gone holds
  // nothing to protect, and the comparison by name above has covered it.
  Data := FinalPathOf(DataDir);
  if Data = '' then
    Exit;
  if DirExists(AppDir) then
  begin
    App := FinalPathOf(AppDir);
    if (App = '') or IsSameOrInside(Data, App) or IsSameOrInside(App, Data) then
      Exit;
  end;
  Result := True;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  DataRoot: String;
  DataDir: String;
  ImagesDir: String;
begin
  // Before the files go, while {app} still names them; nothing here asks or deletes data.
  if CurUninstallStep = usUninstall then
    RemoveLoginEntry(ExpandConstant('{app}'));

  if CurUninstallStep = usPostUninstall then
  begin
    RemoveRetiredBackupOnUninstall(ExpandConstant('{app}'));
    // The profile the *installing* user named, not the one this uninstaller happens to
    // be elevated as. Falls back to this account only when nothing was recorded.
    DataRoot := UninstallUserDataDir;
    if DataRoot = '' then
      DataRoot := ExpandConstant('{localappdata}');
    DataDir := AddBackslash(DataRoot) + 'MentorRecorder';
    // Not part of the data this prompt offers to delete ([Dirs] uninsneveruninstall); the
    // prompt names it so the answer is not mistaken for "everything is gone".
    ImagesDir := AddBackslash(ExpandConstant('{app}')) + NoteImagesDirName;

    // Nothing is ever deleted without this prompt, and its default answer is "No". A folder with a
    // link on the way to it, or one that is or leads to the installation folder or a folder around or
    // inside it, is not even offered (IsRemovableUserDataDir).
    if DirExists(DataDir) and (not IsRemovableUserDataDir(DataDir, ExpandConstant('{app}'))) then
      Log('Not offering to delete ' + DataDir + ': it or a folder above it is a link, or it is or leads to the installation folder or a folder around or inside it')
    else if DirExists(DataDir) then
      if MsgBox(FmtMessage(CustomMessage('RemoveUserData'), [DataDir, ImagesDir]), mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
        if (not DelTree(DataDir, True, True, True)) or DirExists(DataDir) then
        begin
          Log('Could not completely remove user data at ' + DataDir);
          MsgBox(FmtMessage(CustomMessage('UserDataRemaining'), [DataDir]), mbError, MB_OK);
          Exit;
        end;

    RegDeleteKeyIncludingSubkeys(HKEY_LOCAL_MACHINE, UserDataRegKey);
  end;
end;
