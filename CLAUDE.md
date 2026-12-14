# valorant-store

顯示 VALORANT 每日商店（和夜市）的 Windows 小工具，可加多個帳號。功能與規則見 [docs/PLAN.md](docs/PLAN.md)。

和上層「桌面程式」不同的地方：
- 資料放 exe 旁的 `data` 資料夾（故意做成可攜：刪掉資料夾就清乾淨，README 有寫）。舊版放 `%LOCALAPPDATA%\ValorantStore`，第一次執行時 `PrepareDataDir` 會搬過來
- Release 檔是 `out\ValorantStore.zip`（`build.ps1` 一起產生，解開是一個 `ValorantStore` 資料夾），不是 exe
- 目前的 `v1.3` 是三段規則訂下前發的；下一版是 `v1.4.0`（`src/version.h` 已經是 1.4.0，發版時把 PLAN.md 的 `v1.4 (unreleased)` 換成日期）

## 結構
- `src/main.cpp`：登入（每個帳號一個 WebView2 profile，從 Riot 轉址的網址拿 token）、WinHTTP 請求、帳號和資料檔、視窗
  - 商店頁的訊息一律先 `Defer`（PostMessage）再在 `Handle()` 處理。訊息格式見 PLAN.md 的 App shell；新增動詞兩邊（`Handle()` 和頁面的 `send`）都要改
  - 登入頁不接訊息。`LockDown()` 對商店頁和登入頁都關掉瀏覽器行為；右鍵選單只在輸入框出現（貼密碼用）。登入頁的新視窗不擋（Google、Apple 等第三方登入可能要開）
- `src/core.h`：純函式（Riot／valorant-api.com 回應的解析、登入轉址、資料檔文字、送給頁面的 JSON），`tests/core.test.cpp` 測它
  - JSON 用 Windows.Data.Json 讀，所以 C++ 測試要連 `windowsapp.lib`、只能在 Windows 跑
  - 不要用 `swprintf` 這類 printf 家族：exe 會多約 25 KB
- `src/ui.html`：商店頁
  - 純函式區是 `// ---------- core (pure: no DOM) ----------` 到 `// ---------- page ----------`，`tests/ui.test.js` 測它
  - 高度回報給 `FitClient`：C++ 先調寬度再送 `accounts`，新寬度常常晚一步才到頁面（名稱折行不同）。所以畫完後一秒內 body 大小一變就再回報；只回報一次的話，視窗常多出約 60px 空白
  - body 底色要和 main.cpp 的 `kBg` 一致（頁面畫出來前視窗先顯示這個色）
- `res/app.ico`：紅底白色購物袋，`tools/make-icon.ps1` 產生

## 建置與驗證
- 建置 → `out\valorant-store.exe`（約 430 KB）和 `out\ValorantStore.zip`
- 測試：`node tests/ui.test.js`、`build.ps1 -Test`
- headless 截圖：沒有 `chrome.webview` 時頁面用 `fakeHost` 的假帳號（夜市、Signed out、錯誤三種狀態都有）
- 實際 exe：從 `out\` 跑會用 `out\data` 裡真的帳號。要空的資料就把 exe 複製到 `out\` 底下另一個資料夾，測完刪掉；不能放在 TEMP 底下（包括 scratchpad），`InTempDir()` 會當成從 zip 直接執行而拒絕

## 慣例
- 介面語言：英文。造型名稱的語言則跟 Windows 慣用語言（`SkinLanguage`）：valorant-api.com 有的語言才用，其他用英文
