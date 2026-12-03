#include "app/lang.h"

#include <atomic>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/log.h"
#include "platform/platform.h"

namespace m72::app::lang {

namespace {
// English -> Japanese. Keys are the exact English texts in the code; {0}, {1}, ... are filled in by
// trf / tr_message. This file is UTF-8, and tools/scripts/make_ui_font.py puts every kanji used here
// into the UI font (rebuild the font after adding new ones).
struct Entry { const char* en; const char* ja; };
const Entry kJapanese[] = {
    // ---- Settings menu: title, pages, Close
    {"Settings", "設定"},
    {"Gameplay", "ゲームプレイ"},
    {"Graphics", "グラフィック"},
    {"Sound", "サウンド"},
    {"Controls", "操作"},
    {"Saves", "セーブ"},
    {"Cheats", "チート"},
    {"Close   (F1)", "閉じる   (F1)"},
    {"OK", "OK"},
    {"On", "オン"},
    {"Off", "オフ"},
    {"Normal", "通常"},
    // Graphics
    {"Window   (F11 = fullscreen)", "ウィンドウ   (F11 = フルスクリーン)"},
    {"Full", "全画面"},
    {"Screen shape", "画面の形"},
    {"Screen shape   (restart to apply)", "画面の形   (再起動で反映)"},
    {"Widescreen", "ワイド"},
    {"Tablet", "タブレット"},
    {"Phone", "スマホ"},
    {"This is a beta feature NOT present in the original game. There WILL be graphical glitches due to the "
     "original game not being designed to show more than a phone slice.",
     "これは元のゲームには無いベータ版の機能です。元のゲームはスマホの画面より広い範囲を映す作りになって"
     "いないため、表示の乱れが必ず起こります。"},
    {"Game picture", "ゲーム画面"},
    {"Fit window", "ウィンドウに合わせる"},
    {"Native {0}", "等倍 {0}"},
    {"Render resolution", "描画解像度"},
    {"Render resolution   (restart to apply)", "描画解像度   (再起動で反映)"},
    {"Render resolution   (restart to re-match)", "描画解像度   (再起動で合わせ直し)"},
    {"Match", "画面サイズ"},
    {"1× = original 720×1280. Higher = supersampling.", "1× = 元の720×1280。それより上はスーパーサンプリング。"},
    {"Anti-aliasing (MSAA)", "アンチエイリアス (MSAA)"},
    {"Frame rate", "フレームレート"},
    {"Display", "ディスプレイ"},
    {"Background", "背景"},
    {"Artwork", "イラスト"},
    {"Black", "黒"},
    // Sound
    {"Master volume", "マスター音量"},
    {"Sound on", "音あり"},
    {"Muted", "ミュート"},
    {"BGM, effect and voice levels are in the game's own Options menu.",
     "BGM・効果音・ボイスの音量は、ゲーム内のオプションで変えられます。"},
    // Controls
    {"Controller cursor speed", "コントローラーのカーソル速度"},
    {"Slow", "遅い"},
    {"Fast", "速い"},
    {"Mouse & keyboard", "マウスとキーボード"},
    {"Left click: tap (hold to drag)", "左クリック: タップ（押したままでドラッグ）"},
    {"Right click / Esc / Backspace: back", "右クリック / Esc / Backspace: 戻る"},
    {"F1: this menu    F11: fullscreen", "F1: このメニュー    F11: フルスクリーン"},
    {"Text boxes: Enter OK, Esc cancel", "文字入力: Enter で決定、Esc でキャンセル"},
    {"Controller", "コントローラー"},
    {"Left stick / D-pad: cursor    A: tap", "左スティック / 十字キー: カーソル    A: タップ"},
    {"B: back    Right stick: swipe", "B: 戻る    右スティック: スワイプ"},
    {"Start / B: skip movies", "Start / B: ムービーをスキップ"},
    // Gameplay
    {"Language / 言語", "言語 / Language"},
    {"Summoning", "召喚"},
    {"No Random Gacha", "ランダムガチャなし"},
    {"Normal summons", "通常の召喚"},
    {"No Overleveling Bosses (Hard Mode)", "推奨Lv超えなし（ハードモード）"},
    {"Hard Mode", "ハードモード"},
    {"Event order", "イベントの順番"},
    {"Story order", "ストーリー順"},
    {"Original", "元の順番"},
    {"No Gacha Popups", "ガチャのポップアップなし"},
    {"Hide settings menu button by default", "設定メニューのボタンを普段は隠す"},
    // Saves
    {"Import save data", "セーブデータの取り込み"},
    {"Available once the game files are set up.", "ゲームファイルの設定が終わると使えます。"},
    {"Save slots", "セーブスロット"},
    {"Save slots   (page {0} / {1})", "セーブスロット   ({0} / {1} ページ)"},
    {"from phone", "スマホから"},
    {"new game", "ニューゲーム"},
    {"{0}   Rank {1}", "{0}   プレイヤーLv {1}"},
    {"\xE2\x97\x80  Prev", "\xE2\x97\x80  前へ"},
    {"Next  \xE2\x96\xB6", "次へ  \xE2\x96\xB6"},
    {"Start a new save...", "新しいセーブを始める..."},
    {"Changing the save restarts the game.", "セーブを切り替えるとゲームが再起動します。"},
    {"Choosing a folder...", "フォルダーを選んでいます..."},
    {"Import save data from your phone...", "スマホのセーブデータを取り込む..."},
    {"Choose the folder copied from your phone:", "スマホからコピーしたフォルダーを選んでください:"},
    {"The save becomes a new save slot.", "取り込んだセーブは新しいセーブスロットになります。"},
    {"Delete", "削除"},
    {"playing", "プレイ中"},
    {"No Megido 72 save was found there.", "そこにはメギド72のセーブがありませんでした。"},
    {"Choose the files folder from your phone (it contains _xxx_user_data).",
     "スマホの files フォルダー（_xxx_user_data が入っているもの）を選んでください。"},
    {"Imported as \"{0}\".", "「{0}」として取り込みました。"},
    {"Choose it under Save slots to play it.", "プレイするには、セーブスロットで選んでください。"},
    {"Select your save data (com.dena.a12021245/files from your phone)",
     "セーブデータを選択（スマホの com.dena.a12021245/files）"},
    {"Restarting into \"{0}\"...", "「{0}」で再起動しています..."},
    {"That save is no longer there.", "そのセーブはもうありません。"},
    {"\"{0}\" was deleted.", "「{0}」を削除しました。"},
    {"\"{0}\" was moved to the {1}.", "「{0}」を{1}に移動しました。"},
    {"\"{0}\" could not be deleted.", "「{0}」を削除できませんでした。"},
    {"You are playing \"{0}\".", "「{0}」をプレイ中です。"},
    {"Recycle Bin", "ごみ箱"},
    {"Trash", "ごみ箱"},
    // Cheats
    {"Stamina", "スタミナ"},
    {"Infinite ST", "ST無限"},
    {"ソピア shop", "ソピア交換所"},
    {"Free", "無料"},
    {"Buy anything there without spending ソピア.", "ソピアを使わずに何でも交換できます。"},
    {"Unit levels", "メギドのレベル"},
    {"Available while playing.", "ゲームのプレイ中に使えます。"},
    {"Max all unit levels", "全メギドを最大レベルに"},
    {"Max a unit's level...", "メギドを選んで最大レベルに..."},
    {"Max a unit's level", "メギドを選んで最大レベルに"},
    {"Story Viewer", "ストーリー閲覧"},
    {"Unlock Story Viewer", "ストーリー閲覧を全開放"},
    {"Unlocks the entire story for reading via the in-game story reader.",
     "ゲーム内の「ストーリーを読む」で、全ストーリーを読めるようにします。"},
    {"Maxing every unit...", "全メギドを最大にしています..."},
    {"Putting the units back...", "メギドを元に戻しています..."},
    {"Maxing {0}...", "{0}を最大にしています..."},
    {"Putting {0} back...", "{0}を元に戻しています..."},
    {"Max all unit levels is on. Turn it off to switch single units.",
     "「全メギドを最大レベルに」がオンです。1体ずつ切り替えるにはオフにしてください。"},
    {"{0} is already at its max.", "{0}はすでに最大です。"},
    {"Loading your units...", "メギドを読み込んでいます..."},
    {"Max all unit levels is on: every unit is maxed.", "「全メギドを最大レベルに」がオン: 全メギドが最大です。"},
    {"Click a unit to max it (highest evolution, Lv 80); click it again to put it back.",
     "クリックで最大に（最終進化・Lv 80）、もう一度クリックで元に戻します。"},
    {"{0} units.", "{0}体。"},
    {"No units.", "メギドがいません。"},
    {"Putting back...", "元に戻しています..."},
    {"Maxing...", "最大にしています..."},
    {"ON   (was Lv {0})", "オン   (元は Lv {0})"},
    {"Page {0} / {1}", "{0} / {1} ページ"},
    // the question box
    {"Are you sure?", "本当によろしいですか？"},
    {"This will break the game's intended flow and balance significantly.", "ゲーム本来の流れとバランスが大きく崩れます。"},
    {"Yes", "はい"},
    {"Cancel", "キャンセル"},
    {"Start a new save?", "新しいセーブを始めますか？"},
    {"The game restarts with a new game from the prologue, in a new save slot. The save you are playing now is kept.",
     "ゲームが再起動し、新しいセーブスロットでプロローグから始まります。今プレイ中のセーブはそのまま残ります。"},
    {"Start", "始める"},
    {"Change to \"{0}\"?", "「{0}」に切り替えますか？"},
    {"The game restarts and opens that save. The save you are playing now is kept.",
     "ゲームが再起動し、そのセーブを開きます。今プレイ中のセーブはそのまま残ります。"},
    {"Change", "切り替える"},
    {"Delete \"{0}\"?", "「{0}」を削除しますか？"},
    {"Delete \"{0}\" permanently?", "「{0}」を完全に削除しますか？"},
    {"{0}. ", "{0}。"},
    {"{0}, Rank {1}. ", "{0}、プレイヤーLv {1}。"},
    {"The save is moved to the {0}.", "セーブは{0}に移動します。"},
    {"It could not be moved to the {0}.", "{0}に移動できませんでした。"},
    // the game patch's answers to the Cheats page (tr_message)
    {"Every unit is at max evolution and level ({0} changed).", "全メギドが最終進化・最大レベルになりました（{0}体を変更）。"},
    {"Every unit was already maxed.", "全メギドがすでに最大でした。"},
    {"1 unit is back at its own level.", "1体が元のレベルに戻りました。"},
    {"1 unit is back at its own level ({0} still maxed singly).", "1体が元のレベルに戻りました（{0}体は個別に最大のまま）。"},
    {"{0} units are back at their own levels.", "{0}体が元のレベルに戻りました。"},
    {"{0} units are back at their own levels ({1} still maxed singly).",
     "{0}体が元のレベルに戻りました（{1}体は個別に最大のまま）。"},
    {"That unit is not in your roster.", "そのメギドは仲間にいません。"},
    {"{0} is already at max evolution and Lv 80.", "{0}はすでに最終進化・Lv 80です。"},
    {"{0} is now at max evolution and Lv 80.", "{0}が最終進化・Lv 80になりました。"},
    {"{0} stays maxed: Max all unit levels is on.", "{0}は最大のままです（「全メギドを最大レベルに」がオン）。"},
    {"{0} is back at Lv {1}.", "{0}が Lv {1} に戻りました。"},
    {"Available after the power-up tutorial.", "強化のチュートリアルの後で使えます。"},
    // ---- save slot names (app::slots::shown_label)
    {"New game", "ニューゲーム"},
    {"Phone save", "スマホのセーブ"},
    {"Save {0}", "セーブ {0}"},
    {"Phone save {0}", "スマホのセーブ {0}"},
    // ---- launcher, first-start setup, messages
    {"Megido 72 for PC", "PC版"},
    {"Start new save", "新しいセーブを始める"},
    {"A new game from the prologue", "プロローグから新しく始めます"},
    {"No saves yet", "セーブはまだありません"},
    {"1 save", "セーブ 1件"},
    {"{0} saves", "セーブ {0}件"},
    {"{0}  \xC2\xB7  last: {1}", "{0}  \xC2\xB7  前回: {1}"},
    {"Select existing save", "セーブを選ぶ"},
    {"Quit", "終了"},
    {"F1: Settings (import save data)     F11: Fullscreen", "F1: 設定（セーブデータの取り込み）     F11: フルスクリーン"},
    {"Select a save", "セーブを選択"},
    {"No progress recorded yet", "まだ記録がありません"},
    {"{0}    Rank {1}", "{0}    プレイヤーLv {1}"},
    {"Last played {0}", "最後のプレイ {0}"},
    {"< Prev", "< 前へ"},
    {"Next >", "次へ >"},
    {"Back", "戻る"},
    {"Delete save", "セーブの削除"},
    {"Delete \"{0}\"{1}?\n\nThe save folder is moved to the {2}.", "「{0}」{1}を削除しますか？\n\nセーブフォルダーは{2}に移動します。"},
    {" ({0})", "（{0}）"},
    {" ({0}, Rank {1})", "（{0}、プレイヤーLv {1}）"},
    {"\"{0}\" could not be moved to the {1}.\n\nDelete it permanently?", "「{0}」を{1}に移動できませんでした。\n\n完全に削除しますか？"},
    {"Delete permanently", "完全に削除"},
    {"The save could not be deleted.", "セーブを削除できませんでした。"},
    {"The game needs two components to run: the APK and the offline data.",
     "ゲームを動かすには、APK とオフラインデータの2つが必要です。"},
    {"Please select the location of the APK.", "APK の場所を選んでください。"},
    {"Please select the location of the offline data.", "オフラインデータの場所を選んでください。"},
    {"Offline data", "オフラインデータ"},
    {"Select APK", "APK を選ぶ"},
    {"Select offline data", "オフラインデータを選ぶ"},
    {"Optionally, you can import save data from your phone. Please select save data, or press skip to start a new game.",
     "スマホのセーブデータを取り込むこともできます。\nセーブデータを選ぶか、「スキップ」を押して\n新しくゲームを始めてください。"},
    {"Select save data", "セーブデータを選ぶ"},
    {"Skip", "スキップ"},
    {"The file chooser could not be opened", "ファイル選択画面を開けませんでした"},
    {"This system has no file chooser for programs (on Linux: xdg-desktop-portal or zenity).\n\nPut the APK and the "
     "offline data (or links to them) in this program's folder, up to two folders deep: they are then found automatically.",
     "このシステムには、プログラムが使えるファイル選択画面がありません（Linux では xdg-desktop-portal か zenity）。\n\n"
     "APK とオフラインデータ（またはそのリンク）をこのプログラムのフォルダー（2階層下まで）に置くと、自動で見つかります。"},
    {"the main APK", "メインの APK"},
    {"the game's program code", "ゲームのプログラム"},
    {"the music and other assets", "音楽などのデータ"},
    {"This APK is only one part of the game. Please also select {0} ({1}).\n\nThe XAPK contains every part, so you can "
     "select that instead.",
     "この APK はゲームの一部だけです。{0}（{1}）も選んでください。\n\nXAPK にはすべてが入っているので、代わりに XAPK を"
     "選ぶこともできます。"},
    {"Select {0}", "{0} を選ぶ"},
    {"Choose a different file", "別のファイルを選ぶ"},
    {"APK file", "APK ファイル"},
    {"Wrong file", "違うファイルです"},
    {"This is not {0} from Megido 72 version 2.0.1.", "これはメギド72 バージョン 2.0.1 の {0} ではありません。"},
    {"This file can't be used", "このファイルは使えません"},
    {"This folder can't be used", "このフォルダーは使えません"},
    {"No save data found", "セーブデータが見つかりません"},
    {"Select the Megido 72 APK or XAPK (version 2.0.1)", "メギド72 の APK または XAPK を選択（バージョン 2.0.1）"},
    {"Megido 72 APK / XAPK", "メギド72 APK / XAPK"},
    {"Select the offline data (Android/data/com.dena.a12021245/files)",
     "オフラインデータを選択（Android/data/com.dena.a12021245/files）"},
    {"Preparing the game files", "ゲームファイルを準備しています"},
    {"Unpacking the APKs (first start only)", "APK を展開しています（初回のみ）"},
    {"Megido 72 can't start", "メギド72を起動できません"},
    {"The game files could not be prepared", "ゲームファイルを準備できませんでした"},
    {"Loading...", "読み込み中..."},
    {"The game could not restart by itself. Please start it again.",
     "ゲームを自動で再起動できませんでした。もう一度起動してください。"},
    {"The game's program files could not be loaded (see m72host.log).",
     "ゲームのプログラムファイルを読み込めませんでした（m72host.log を参照）。"},
    {"Saving failed: the save could not be written. Is the disk full?",
     "セーブに失敗しました: セーブデータを書き込めませんでした。ディスクがいっぱいではありませんか？"},
    // the game files' checks (app::gamefiles)
    {"This is not the offline version (2.0.1) of Megido 72. The PC version needs version 2.0.1 (the last release, "
     "which plays without the servers).",
     "これはメギド72のオフライン版（2.0.1）ではありません。PC版にはバージョン 2.0.1（サーバーなしで遊べる最終版）が"
     "必要です。"},
    {" (gk_asset_pack.apk is missing.)", "（gk_asset_pack.apk がありません。）"},
    {"Megido 72's main APK (com.dena.a12021245.apk, version 2.0.1) was not found.",
     "メギド72のメイン APK（com.dena.a12021245.apk、バージョン 2.0.1）が見つかりません。"},
    {"config.arm64_v8a.apk (the game's program code; on a phone split_config.arm64_v8a.apk) is missing. It comes "
     "with the main APK in the XAPK.",
     "config.arm64_v8a.apk（ゲームのプログラム。スマホでは split_config.arm64_v8a.apk）がありません。XAPK には"
     "メイン APK と一緒に入っています。"},
    {"gk_asset_pack.apk (the game's music and other assets; on a phone split_gk_asset_pack.apk) is missing. It "
     "comes with the main APK in the XAPK.",
     "gk_asset_pack.apk（ゲームの音楽などのデータ。スマホでは split_gk_asset_pack.apk）がありません。XAPK には"
     "メイン APK と一緒に入っています。"},
    {"No file was chosen.", "ファイルが選ばれていません。"},
    {"The file {0} does not exist.", "ファイル {0} がありません。"},
    {"The file does not exist.", "ファイルがありません。"},
    {"This is not an APK or XAPK file.", "APK または XAPK ファイルではありません。"},
    {"This XAPK does not contain Megido 72 (com.dena.a12021245.apk).",
     "この XAPK にはメギド72（com.dena.a12021245.apk）が入っていません。"},
    {"This XAPK has no arm64 program files (config.arm64_v8a.apk). Use the XAPK for 64-bit ARM phones.",
     "この XAPK には arm64 用のプログラム（config.arm64_v8a.apk）がありません。64ビット ARM スマホ用の XAPK を"
     "使ってください。"},
    {"The folder does not exist.", "フォルダーがありません。"},
    {"This folder has no Megido 72 game data. Choose the folder Android/data/com.dena.a12021245/files copied from "
     "your phone (about 6 GB, with around 2,000 DBGK... .mvgl files).",
     "このフォルダーにはメギド72のゲームデータがありません。スマホからコピーした Android/data/com.dena.a12021245/files "
     "フォルダーを選んでください（約 6 GB、DBGK... .mvgl ファイルが約 2,000 個）。"},
    {"Cannot open {0}", "{0} を開けません"},
    {"Cannot read the XAPK (damaged file?).", "XAPK を読み込めません（ファイルが壊れている？）。"},
    {"Not enough free disk space: the game files need {0} MB in {1}.",
     "ディスクの空きが足りません: ゲームファイルには {1} に {0} MB 必要です。"},
    {"Cannot write to {0}.", "{0} に書き込めません。"},
    {"Writing the game files failed (disk full?).", "ゲームファイルを書き込めませんでした（ディスクがいっぱい？）。"},
    {"The XAPK is damaged: {0}", "XAPK が壊れています: {0}"},
    {"There is no Megido 72 save in this folder. Choose the folder Android/data/com.dena.a12021245/files copied "
     "from your phone (it contains _xxx_user_data).",
     "このフォルダーにはメギド72のセーブがありません。スマホからコピーした Android/data/com.dena.a12021245/files "
     "フォルダー（_xxx_user_data が入っているもの）を選んでください。"},
};

std::atomic<int> g_lang{static_cast<int>(Lang::English)};
std::atomic<unsigned> g_generation{0};

struct Table {
    std::unordered_map<std::string_view, const char*> exact;
    std::vector<const Entry*> patterns;   // entries with {0}
};
const Table& table() {
    static const Table t = [] {
        Table r;
        for (const Entry& e : kJapanese) {
            r.exact.emplace(e.en, e.ja);
            if (std::string_view(e.en).find("{0}") != std::string_view::npos) r.patterns.push_back(&e);
        }
        return r;
    }();
    return t;
}

// Each English text without a translation is logged once (Japanese on), to find gaps.
void note_missing(const std::string& en) {
    static std::mutex mu;
    static std::unordered_set<std::string> seen;
    std::lock_guard lk(mu);
    if (seen.insert(en).second) LOG_W("lang: no Japanese for \"%s\"", en.c_str());
}

// `pattern` with {N} replaced by args[N].
std::string fill(std::string_view pattern, const std::vector<std::string>& args) {
    std::string out;
    for (std::size_t i = 0; i < pattern.size();) {
        if (pattern[i] == '{' && i + 2 < pattern.size() && pattern[i + 1] >= '0' && pattern[i + 1] <= '9' && pattern[i + 2] == '}') {
            const std::size_t n = static_cast<std::size_t>(pattern[i + 1] - '0');
            if (n < args.size()) out += args[n];
            i += 3;
        } else {
            out += pattern[i++];
        }
    }
    return out;
}

// Matches `text` against an English pattern ("{0} is back at Lv {1}."); the pieces at the {N} go to
// *args. The text after the last {N} must end the text.
bool match(std::string_view pattern, std::string_view text, std::vector<std::string>* args) {
    args->clear();
    std::size_t p = 0, t = 0;
    for (;;) {
        const std::size_t ph = pattern.find('{', p);
        const bool more = ph != std::string_view::npos && ph + 2 < pattern.size() && pattern[ph + 2] == '}';
        const std::string_view lit = pattern.substr(p, (more ? ph : pattern.size()) - p);
        if (text.substr(t, lit.size()) != lit) return false;
        t += lit.size();
        if (!more) return t == text.size();
        p = ph + 3;
        // the piece runs to the next literal (to the end of the text for the last one)
        const std::size_t next = pattern.find('{', p);
        const std::string_view after = pattern.substr(p, (next == std::string_view::npos ? pattern.size() : next) - p);
        std::size_t end;
        if (next == std::string_view::npos) {
            if (text.size() < t + after.size() || text.substr(text.size() - after.size()) != after) return false;
            end = text.size() - after.size();
        } else {
            end = after.empty() ? text.size() : text.find(after, t);
            if (end == std::string_view::npos) return false;
        }
        if (end <= t) return false;
        const std::size_t n = static_cast<std::size_t>(pattern[ph + 1] - '0');
        if (args->size() <= n) args->resize(n + 1);
        (*args)[n] = std::string(text.substr(t, end - t));
        t = end;
    }
}
}  // namespace

Lang system() {
    const std::string l = platform::ui_language();
    return l.size() >= 2 && (l[0] == 'j' || l[0] == 'J') && (l[1] == 'a' || l[1] == 'A') ? Lang::Japanese : Lang::English;
}

Lang resolve(const std::string& setting) {
    if (setting == "japanese") return Lang::Japanese;
    if (setting == "english") return Lang::English;
    return system();
}

void set(Lang l) {
    if (g_lang.exchange(static_cast<int>(l)) != static_cast<int>(l)) {
        ++g_generation;
        LOG_I("language: %s", l == Lang::Japanese ? "Japanese" : "English");
    }
}

Lang current() { return static_cast<Lang>(g_lang.load()); }

unsigned generation() { return g_generation.load(); }

std::string tr(const std::string& en) {
    if (!japanese()) return en;
    const auto& t = table().exact;
    const auto it = t.find(en);
    if (it != t.end()) return it->second;
    note_missing(en);
    return en;
}

std::string trf(const std::string& en_pattern, std::initializer_list<std::string> args) {
    return fill(tr(en_pattern), std::vector<std::string>(args));
}

std::string tr_message(const std::string& en) {
    if (!japanese() || en.empty()) return en;
    const Table& t = table();
    if (const auto it = t.exact.find(en); it != t.exact.end()) return it->second;
    std::vector<std::string> args;
    for (const Entry* e : t.patterns)
        if (match(e->en, en, &args)) return fill(e->ja, args);
    note_missing(en);
    return en;
}

}  // namespace m72::app::lang
