/**
 * Stremio Origin — Google Drive Cloud Settings Sync (Google Apps Script Web App)
 *
 * 100% Cloud-Hosted on Google's infrastructure — stores your synced settings directly
 * in YOUR own Google Drive (folder: "StremioOriginSync").
 * Zero Docker, zero VPS, zero OAuth token expiration, 100% free!
 *
 * Setup (60 seconds):
 *   1. Open https://script.google.com  ->  New Project
 *   2. Paste this entire file into Code.gs and Save (Ctrl+S)
 *   3. Click "Deploy" -> "New deployment" -> Type: "Web app"
 *      - Execute as: Me
 *      - Who has access: Anyone
 *   4. Authorize Drive access once, then copy the Web App URL:
 *      https://script.google.com/macros/s/.../exec
 *   5. Enter that URL + any secret Sync Code in Stremio Origin (LG TV & Android Phone).
 */

const FOLDER_NAME = "StremioOriginSync";
const MAX_KEYS = 200;
const VAULT_RE = /^[a-f0-9]{16,64}$/;
const KEY_RE = /^[A-Za-z0-9_.-]{1,64}$/;

function jsonOut(obj) {
  return ContentService
    .createTextOutput(JSON.stringify(obj))
    .setMimeType(ContentService.MimeType.JSON);
}

function sha256Hex(str) {
  const bytes = Utilities.computeDigest(
    Utilities.DigestAlgorithm.SHA_256,
    str,
    Utilities.Charset.UTF_8
  );
  return bytes
    .map(function (b) {
      const v = b < 0 ? b + 256 : b;
      return (v < 16 ? "0" : "") + v.toString(16);
    })
    .join("");
}

function timingSafeEq(a, b) {
  if (typeof a !== "string" || typeof b !== "string" || a.length !== b.length) return false;
  let diff = 0;
  for (let i = 0; i < a.length; i++) diff |= a.charCodeAt(i) ^ b.charCodeAt(i);
  return diff === 0;
}

function getSyncFolder() {
  const it = DriveApp.getFoldersByName(FOLDER_NAME);
  if (it.hasNext()) return it.next();
  return DriveApp.createFolder(FOLDER_NAME);
}

function getVaultFile(folder, vaultId) {
  const name = "vault-" + vaultId + ".json";
  const it = folder.getFilesByName(name);
  return it.hasNext() ? it.next() : null;
}

function readVault(folder, vaultId) {
  const f = getVaultFile(folder, vaultId);
  if (!f) return null;
  try {
    return JSON.parse(f.getBlob().getDataAsString("UTF-8"));
  } catch (e) {
    return null;
  }
}

function writeVault(folder, vaultId, data) {
  const name = "vault-" + vaultId + ".json";
  const json = JSON.stringify(data);
  const f = getVaultFile(folder, vaultId);
  if (f) {
    f.setContent(json);
  } else {
    folder.createFile(name, json, MimeType.PLAIN_TEXT);
  }
}

function sanitizeKeys(raw) {
  const out = {};
  if (!raw || typeof raw !== "object" || Array.isArray(raw)) return out;
  let count = 0;
  const entries = Object.keys(raw);
  for (let i = 0; i < entries.length && count < MAX_KEYS; i++) {
    const k = entries[i];
    if (!KEY_RE.test(k)) continue;
    const v = raw[k];
    if (!Array.isArray(v) || v.length < 3) continue;
    const val = typeof v[0] === "string" ? v[0] : "";
    const ts = Number(v[1]);
    const dev = typeof v[2] === "string" ? v[2].slice(0, 40) : "";
    if (val.length > 256 || !isFinite(ts) || ts < 0) continue;
    out[k] = [val, Math.floor(ts), dev];
    count++;
  }
  return out;
}

function isNewer(aTs, aDev, bTs, bDev) {
  return aTs > bTs || (aTs === bTs && String(aDev || "") > String(bDev || ""));
}

/* Health check endpoint: GET https://script.google.com/macros/s/.../exec */
function doGet(e) {
  return jsonOut({
    ok: true,
    service: "stremio-origin-sync",
    backend: "google-drive",
    version: 1,
  });
}

/* Main two-way sync endpoint: POST JSON { op: "sync"|"push"|"pull"|"delete", vaultId, token, keys } */
function doPost(e) {
  const lock = LockService.getScriptLock();
  try {
    lock.waitLock(15000);
  } catch (err) {
    return jsonOut({ ok: false, code: 503, error: "Sync busy, try again" });
  }

  try {
    const rawBody = e && e.postData && e.postData.contents ? e.postData.contents : "{}";
    if (rawBody.length > 128 * 1024) {
      return jsonOut({ ok: false, code: 413, error: "Payload too large" });
    }
    let body;
    try {
      body = JSON.parse(rawBody);
    } catch (err) {
      return jsonOut({ ok: false, code: 400, error: "Malformed JSON" });
    }

    const op = String(body.op || "sync");
    const vaultId = String(body.vaultId || "");
    const token = String(body.token || "");

    if (!VAULT_RE.test(vaultId)) {
      return jsonOut({ ok: false, code: 400, error: "Invalid vault id" });
    }
    if (token.length < 16 || token.length > 128) {
      return jsonOut({ ok: false, code: 401, error: "Missing auth token" });
    }

    const tokenHash = sha256Hex(token);
    const folder = getSyncFolder();
    const existing = readVault(folder, vaultId);

    if (existing && !timingSafeEq(existing.tokenHash, tokenHash)) {
      return jsonOut({ ok: false, code: 401, error: "Unauthorized" });
    }

    if (op === "pull") {
      if (!existing) {
        return jsonOut({ ok: false, code: 404, error: "Vault not found" });
      }
      return jsonOut({
        ok: true,
        v: 1,
        rev: existing.rev || 1,
        updatedAt: existing.updatedAt || 0,
        keys: existing.keys || {},
      });
    }

    if (op === "delete") {
      const f = getVaultFile(folder, vaultId);
      if (f) f.setTrashed(true);
      return jsonOut({ ok: true, deleted: true });
    }

    if (op === "push") {
      const keys = sanitizeKeys(body.keys);
      const now = Math.floor(Date.now() / 1000);
      const next = {
        v: 1,
        tokenHash: tokenHash,
        rev: (existing ? existing.rev || 0 : 0) + 1,
        updatedAt: now,
        keys: keys,
      };
      writeVault(folder, vaultId, next);
      return jsonOut({
        ok: true,
        v: 1,
        rev: next.rev,
        updatedAt: now,
        pushed: Object.keys(keys).length,
        pulled: 0,
        keys: keys,
      });
    }

    if (op === "sync") {
      const incoming = sanitizeKeys(body.keys);
      const merged = {};
      if (existing && existing.keys) {
        const ek = Object.keys(existing.keys);
        for (let i = 0; i < ek.length; i++) merged[ek[i]] = existing.keys[ek[i]];
      }

      let pushed = 0;
      let pulled = 0;
      let changed = !existing;

      const ik = Object.keys(incoming);
      for (let i = 0; i < ik.length; i++) {
        const k = ik[i];
        const inEntry = incoming[k];
        const cur = merged[k];
        if (!cur || isNewer(inEntry[1], inEntry[2], cur[1], cur[2])) {
          if (!cur || cur[0] !== inEntry[0] || cur[1] !== inEntry[1] || cur[2] !== inEntry[2]) {
            merged[k] = inEntry;
            pushed++;
            changed = true;
          }
        }
      }

      const mk = Object.keys(merged);
      for (let i = 0; i < mk.length; i++) {
        const k = mk[i];
        const cur = merged[k];
        const inEntry = incoming[k];
        if (!inEntry || isNewer(cur[1], cur[2], inEntry[1], inEntry[2])) {
          if (!inEntry || cur[0] !== inEntry[0]) pulled++;
        }
      }

      const now = Math.floor(Date.now() / 1000);
      const rev = changed ? (existing ? existing.rev || 0 : 0) + 1 : existing.rev || 1;
      const updatedAt = changed ? now : existing.updatedAt || now;

      if (changed) {
        writeVault(folder, vaultId, {
          v: 1,
          tokenHash: tokenHash,
          rev: rev,
          updatedAt: updatedAt,
          keys: merged,
        });
      }

      return jsonOut({
        ok: true,
        v: 1,
        rev: rev,
        updatedAt: updatedAt,
        pushed: pushed,
        pulled: pulled,
        keys: merged,
      });
    }

    return jsonOut({ ok: false, code: 400, error: "Unknown op" });
  } finally {
    lock.releaseLock();
  }
}
