/**
 * Stremio Origin Settings Sync Server - Cloudflare Worker + KV
 * Zero dependencies, global HTTPS edge deployment.
 *
 * v2: the vault is one opaque, end-to-end encrypted blob. The server never sees a setting's name or value; it only
 * stores the bytes, the revision and its time, and writes only when the revision the client read is still current
 * (compare-and-swap). v1 (plaintext per-key LWW) is kept for older clients and older vaults; a v2 vault refuses a v1
 * write, so a plaintext client cannot downgrade it.
 *
 * Bind a KV namespace named `SYNC_VAULTS` in wrangler.toml.
 */

const MAX_BODY_BYTES = 256 * 1024;
const MAX_KEYS = 200;
const MAX_BLOB_BYTES = 128 * 1024;
const VAULT_RE = /^[a-f0-9]{16,64}$/;
const KEY_RE = /^[A-Za-z0-9_.-]{1,64}$/;
const B64_RE = /^[A-Za-z0-9+/]+={0,2}$/;

function jsonResp(obj, status = 200) {
  return new Response(JSON.stringify(obj), {
    status,
    headers: {
      "Content-Type": "application/json; charset=utf-8",
      "Cache-Control": "no-store",
      "Access-Control-Allow-Origin": "*",
      "Access-Control-Allow-Methods": "GET, POST, PUT, DELETE, OPTIONS",
      "Access-Control-Allow-Headers": "Authorization, Content-Type, If-Match",
    },
  });
}

async function sha256Hex(str) {
  const buf = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(str));
  return [...new Uint8Array(buf)].map((b) => b.toString(16).padStart(2, "0")).join("");
}

function timingSafeEq(a, b) {
  if (typeof a !== "string" || typeof b !== "string" || a.length !== b.length) return false;
  let diff = 0;
  for (let i = 0; i < a.length; i++) diff |= a.charCodeAt(i) ^ b.charCodeAt(i);
  return diff === 0;
}

function getBearer(req) {
  const h = req.headers.get("Authorization") || "";
  if (!h.startsWith("Bearer ")) return "";
  const tok = h.slice(7).trim();
  return tok.length >= 16 && tok.length <= 128 ? tok : "";
}

function sanitizeKeys(raw) {
  const out = {};
  if (!raw || typeof raw !== "object" || Array.isArray(raw)) return out;
  let count = 0;
  for (const [k, v] of Object.entries(raw)) {
    if (count >= MAX_KEYS) break;
    if (!KEY_RE.test(k)) continue;
    if (!Array.isArray(v) || v.length < 3) continue;
    const val = typeof v[0] === "string" ? v[0] : "";
    const ts = Number(v[1]);
    const dev = typeof v[2] === "string" ? v[2].slice(0, 40) : "";
    if (val.length > 256 || !Number.isFinite(ts) || ts < 0) continue;
    out[k] = [val, Math.floor(ts), dev];
    count++;
  }
  return out;
}

function validBlob(raw) {
  return typeof raw === "string" && raw.length >= 32 && raw.length <= MAX_BLOB_BYTES && B64_RE.test(raw);
}

function isNewer(aTs, aDev, bTs, bDev) {
  return aTs > bTs || (aTs === bTs && String(aDev || "") > String(bDev || ""));
}

async function readJsonBody(req) {
  const txt = await req.text();
  if (txt.length > MAX_BODY_BYTES) return { err: "Payload too large", status: 413 };
  try {
    const obj = JSON.parse(txt || "{}");
    if (!obj || typeof obj !== "object") return { err: "Invalid JSON", status: 400 };
    return { obj };
  } catch {
    return { err: "Malformed JSON", status: 400 };
  }
}

/* what a conflict hands back: the vault the server has now, so the client can merge and try again */
function currentVault(existing) {
  if (!existing) return { ok: false, code: 409, v: 2, rev: 0, updatedAt: 0, exists: false };
  const base = { ok: false, code: 409, v: existing.v || 1, rev: existing.rev || 0, updatedAt: existing.updatedAt || 0, exists: true };
  if ((existing.v || 1) >= 2) base.blob = existing.blob || "";
  else base.keys = existing.keys || {};
  return base;
}

async function handleVault(req, storage, vaultId, subPath) {
  const token = getBearer(req);
  if (!token) return jsonResp({ ok: false, error: "Missing Bearer token" }, 401);
  const tokenHash = await sha256Hex(token);

  const kvKey = `vault:${vaultId}`;
  const existingRaw = await storage.get(kvKey);
  const existing = existingRaw ? (typeof existingRaw === "string" ? JSON.parse(existingRaw) : existingRaw) : null;

  if (existing && !timingSafeEq(existing.tokenHash, tokenHash)) {
    return jsonResp({ ok: false, error: "Unauthorized" }, 401);
  }

  const isSync = subPath === "/sync";
  const isHistory = subPath === "/history";

  if (req.method === "GET" && isHistory) {
    if (!existing) return jsonResp({ ok: false, error: "Vault not found" }, 404);
    return jsonResp({ ok: true, v: existing.v || 1, rev: existing.rev || 1, history: Array.isArray(existing.history) ? existing.history : [] });
  }

  if (req.method === "GET" && !isSync) {
    if (!existing) return jsonResp({ ok: false, error: "Vault not found" }, 404);
    const out = { ok: true, v: existing.v || 1, rev: existing.rev || 1, updatedAt: existing.updatedAt || 0 };
    if ((existing.v || 1) >= 2) out.blob = existing.blob || "";
    else out.keys = existing.keys || {};
    return jsonResp(out);
  }

  if (req.method === "DELETE" && !isSync) {
    if (!existing) return jsonResp({ ok: false, error: "Vault not found" }, 404);
    await storage.delete(kvKey);
    return jsonResp({ ok: true, deleted: true });
  }

  if (req.method === "PUT" && !isSync) {
    const parsed = await readJsonBody(req);
    if (parsed.err) return jsonResp({ ok: false, error: parsed.err }, parsed.status);
    const body = parsed.obj;
    const wantsV2 = Number(body.v) === 2 || typeof body.blob === "string";

    if (existing && (existing.v || 1) >= 2 && !wantsV2) {
      return jsonResp({ ok: false, code: 409, error: "This vault is encrypted: update the client", v: 2, rev: existing.rev || 0 }, 409);
    }

    if (wantsV2) {
      if (!validBlob(body.blob)) return jsonResp({ ok: false, error: "Invalid vault blob" }, 400);
      const expected = Number(body.expectedRev);
      const curRev = existing ? existing.rev || 0 : 0;
      if (!Number.isInteger(expected) || expected !== curRev) {
        return jsonResp(currentVault(existing), 409);
      }
      const now = Math.floor(Date.now() / 1000);
      const history = Array.isArray(existing && existing.history) ? existing.history.slice(0, 2) : [];
      if (existing && (existing.v || 1) >= 2 && existing.blob) {
        history.unshift({ rev: existing.rev || 0, updatedAt: existing.updatedAt || 0, blob: existing.blob });
      }
      const next = { v: 2, tokenHash, rev: curRev + 1, updatedAt: now, blob: body.blob, history: history.slice(0, 3) };
      await storage.put(kvKey, JSON.stringify(next));
      return jsonResp({ ok: true, v: 2, rev: next.rev, updatedAt: now, pushed: 1, pulled: 0, blob: next.blob });
    }

    const keys = sanitizeKeys(body.keys);
    const now = Math.floor(Date.now() / 1000);
    const next = { v: 1, tokenHash, rev: (existing ? existing.rev || 0 : 0) + 1, updatedAt: now, keys };
    await storage.put(kvKey, JSON.stringify(next));
    return jsonResp({ ok: true, v: 1, rev: next.rev, updatedAt: now, pushed: Object.keys(keys).length, pulled: 0, keys });
  }

  if (req.method === "POST" && isSync) {
    if (existing && (existing.v || 1) >= 2) {
      return jsonResp({ ok: false, code: 409, error: "This vault is encrypted: update the client", v: 2, rev: existing.rev || 0 }, 409);
    }
    const parsed = await readJsonBody(req);
    if (parsed.err) return jsonResp({ ok: false, error: parsed.err }, parsed.status);
    const incoming = sanitizeKeys(parsed.obj.keys);
    const merged = existing && existing.keys ? { ...existing.keys } : {};
    let pushed = 0;
    let pulled = 0;
    let changed = !existing;

    for (const [k, inEntry] of Object.entries(incoming)) {
      const cur = merged[k];
      if (!cur || isNewer(inEntry[1], inEntry[2], cur[1], cur[2])) {
        if (!cur || cur[0] !== inEntry[0] || cur[1] !== inEntry[1] || cur[2] !== inEntry[2]) {
          merged[k] = inEntry;
          pushed++;
          changed = true;
        }
      }
    }

    for (const [k, cur] of Object.entries(merged)) {
      const inEntry = incoming[k];
      if (!inEntry || isNewer(cur[1], cur[2], inEntry[1], inEntry[2])) {
        if (!inEntry || cur[0] !== inEntry[0]) pulled++;
      }
    }

    const now = Math.floor(Date.now() / 1000);
    const rev = changed ? (existing ? existing.rev || 0 : 0) + 1 : existing.rev || 1;
    const updatedAt = changed ? now : existing.updatedAt || now;

    if (changed) {
      const stored = { v: 1, tokenHash, rev, updatedAt, keys: merged };
      await storage.put(kvKey, JSON.stringify(stored));
    }

    return jsonResp({ ok: true, v: 1, rev, updatedAt, pushed, pulled, keys: merged });
  }

  return jsonResp({ ok: false, error: "Method not allowed" }, 405);
}

/* Optional Cloudflare Durable Object for strongly-consistent atomic CAS (bind as SYNC_DO in wrangler.toml) */
export class VaultDO {
  constructor(state) { this.state = state; }
  async fetch(req) {
    const url = new URL(req.url);
    const path = url.pathname.replace(/\/+$/, "") || "/";
    const m = path.match(/^\/v1\/vault\/([a-f0-9]{16,64})(\/sync|\/history)?$/);
    if (!m) return jsonResp({ ok: false, error: "Not found" }, 404);
    return this.state.blockConcurrencyWhile(() => handleVault(req, this.state.storage, m[1], m[2] || ""));
  }
}

export default {
  async fetch(req, env) {
    if (req.method === "OPTIONS") return jsonResp({ ok: true }, 204);

    const url = new URL(req.url);
    const path = url.pathname.replace(/\/+$/, "") || "/";
    const caps = ["v2", "history"];
    if (env && env.SYNC_DO) caps.push("atomic");

    if (req.method === "GET" && (path === "/v1/health" || path === "/health" || path === "/v1/caps")) {
      return jsonResp({ ok: true, service: "stremio-origin-sync", version: 2, caps });
    }

    const m = path.match(/^\/v1\/vault\/([a-f0-9]{16,64})(\/sync|\/history)?$/);
    if (!m) return jsonResp({ ok: false, error: "Not found" }, 404);

    const vaultId = m[1];
    if (!VAULT_RE.test(vaultId)) return jsonResp({ ok: false, error: "Invalid vault id" }, 400);

    if (env && env.SYNC_DO) {
      const stub = env.SYNC_DO.get(env.SYNC_DO.idFromName(vaultId));
      return stub.fetch(req);
    }
    return handleVault(req, env.SYNC_VAULTS, vaultId, m[2] || "");
  },
};
