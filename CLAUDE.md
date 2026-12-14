# valorant-store

顯示 VALORANT 每日商店（和夜市）的 Windows 小工具，可加多個帳號。最早的專案，和上層「桌面程式」有幾處不同：
- 介面 HTML 寫在 `src/main.cpp` 的字串裡，沒有 `src/ui.html`；也沒有測試、GitHub Actions 和 `docs/PLAN.md`
- 資料放 exe 旁的 `data` 資料夾（故意做成可攜：刪掉資料夾就清乾淨，README 有寫）。舊版放 `%LOCALAPPDATA%\ValorantStore`，第一次執行時 `PrepareDataDir` 會搬過來
- 圖示用 `tools/make_icon.py` 產生；`res/app.rc` 沒有版本資訊，版號只在 tag。目前的 `v1.3` 是三段規則訂下前發的，下一版照三段（例如 `v1.4.0`）
- Release 檔是 `out\ValorantStore.zip`（`build.ps1` 一起產生，解開是一個 `ValorantStore` 資料夾），不是 exe
- 介面語言：英文。造型名稱的語言則跟 Windows 慣用語言（`SkinLanguage`）：valorant-api.com 有的語言才用，其他用英文
