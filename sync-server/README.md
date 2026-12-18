# Stremio Origin — Cloud Settings Sync (v1)

**100% felhő alapú (Docker és saját szerver nélküli)** kétirányú beállítás-szinkronizálás LG webOS TV és Android Phone között, valamint újratelepítés utáni visszaállításhoz.

A kliens automatikusan felismeri a felhő-szolgáltatót a megadott URL alapján — **3 ingyenes felhő backend** támogatott:

| Backend | Hol tárolja az adatot? | Beállítás ideje | Docker / VPS? |
|---|---|---|---|
| **1. Google Drive** *(Ajánlott)* | Saját **Google Drive** (`StremioOriginSync` mappa) | ~60 mp (Apps Script) | **Nem** |
| **2. GitHub Secret Gist** | Saját **privát GitHub Gist** | ~20 mp (Token) | **Nem (0 deploy!)** |
| **3. Cloudflare Workers + KV** | Ingyenes Cloudflare Edge KV | ~60 mp (`wrangler deploy`) | **Nem** |

---

## Architektúra & Kétirányú Merge (LWW)

```mermaid
sequenceDiagram
    participant TV as LG webOS TV
    participant CLOUD as Google Drive / GitHub Gist / CF KV
    participant PH as Android Phone

    Note over TV,PH: Mezőszintű Last-Write-Wins (LWW) — semmi sem írja felül a másik eszköz újabb beállítását
    TV->>TV: vaultId = SHA256("stremio-origin-sync-v1:vault:" + code)<br/>token = SHA256("stremio-origin-sync-v1:auth:" + code)
    TV->>CLOUD: Two-way sync (subtitleSize: "4" @ t1)
    CLOUD-->>TV: Merged vault (rev 2: subtitleSize + accent)
    PH->>CLOUD: Two-way sync (vagy Restore újratelepítés után)
    CLOUD-->>PH: Merged vault (minden beállítás visszaállítva!)
```

- **Biztonság:**
  - A nyers **Sync Code** soha nem hagyja el a készüléket — csak az abból SHA-256-tal képzett `vaultId` és `token` utazik HTTPS-en.
  - A Google Drive / Cloudflare backend az első feltöltésnél elmenti `SHA256(token)` értékét (TOFU), és minden későbbi kérésnél időzítés-biztosan ellenőrzi.
  - A kliens **soha** nem szinkronizálja a Stremio `authKey`-t, `user` adatokat, könyvtárat (`lib`), addon listát (`addons`) vagy hardver-specifikus kulcsokat (`tvCaps2`, `netMbps`, `uiScale`, `extPlayer`).
- **Konfliktuskezelés:** minden kulcs `[érték, epochMásodperc, eszközId]` hármasként tárolódik. Ha a TV-n a feliratot, a telefonon a hangsávot állítod át, a 2-irányú szinkron **mindkettőt megtartja**.

---

## 1. Opció: Google Drive Sync (Ajánlott — Saját Google Drive-odban!)

Nincs Google Cloud Console, nincs OAuth 7 napos lejárat, nincs szerverköltség — a Google Apps Script közvetlenül a saját Google Drive-od `StremioOriginSync` mappájába menti a beállításokat!

1. Nyisd meg a [script.google.com](https://script.google.com) oldalt → **Új projekt**.
2. Másold be a [`google-drive/Code.gs`](google-drive/Code.gs) fájl teljes tartalmát és mentsd el (`Ctrl+S`).
3. Jobb felül: **Üzembe helyezés (Deploy)** → **Új üzembe helyezés** → Típus: **Webalkalmazás (Web app)**:
   - **Végrehajtás a következőként:** *Én (Me)*
   - **Kik férhetnek hozzá:** *Bárki (Anyone)* *(a hozzáférést a saját titkos Sync Code-odból képzett SHA-256 token védi!)*
4. Engedélyezd egyszer a Drive hozzáférést, és másold ki a kapott URL-t:
   `https://script.google.com/macros/s/.../exec`
5. Add meg ezt az URL-t + egy tetszőleges (vagy generált) **Sync Code**-ot a telefonon és a TV-n!

---

## 2. Opció: GitHub Secret Gist (0 deploy — azonnali használat!)

Ha semmit nem akarsz deployolni és van GitHub fiókod:

1. Készíts egy Personal Access Tokent a GitHubon (`Settings → Developer settings → Personal access tokens (classic)`) kizárólag a **`gist`** jogosultsággal.
2. Az appban a **Felhő szinkron** beállításnál:
   - **Szerver URL:** `github` *(vagy `https://api.github.com/gists`)*
   - **Szinkronkód:** a `ghp_...` tokened
3. Az app automatikusan létrehoz egy **privát Secret Gist**-et (`stremio-origin-settings.json`), és kétirányban szinkronizál vele. Újratelepítés után ugyanezzel a tokennel automatikusan megtalálja és visszaállítja!

---

## 3. Opció: Cloudflare Workers + KV (Ingyenes globális Edge felhő)

```bash
cd sync-server/cloudflare-worker
npx wrangler kv namespace create SYNC_VAULTS
# Másold be a kapott ID-t a wrangler.toml fájlba
npx wrangler deploy
```

A kapott `https://stremio-origin-sync.<neved>.workers.dev` URL-t + Sync Code-ot add meg a TV-n és a telefonon.

---

## Használat a két appban

- **Android Phone:** `Beállítások` → **Felhő szinkron**
  - Vágólapról beilleszthető a **Google Drive / Cloudflare URL** (vagy egy koppintással kiválasztható a **GitHub Gist** mód!), generálható / másolható a **Sync Code**, és indítható **2-irányú szinkron**, **Feltöltés**, vagy **Visszaállítás felhőből**.
- **LG webOS TV:** `Beállítások` → `Névjegy` → **Felhő szinkron beállítása**
  - Telefonnal beolvasható QR-kódos webes felületen adható meg a Google Drive URL / GitHub Gist / Cloudflare URL + a Sync Code, majd a háttérben automatikusan két irányban szinkronizál!
