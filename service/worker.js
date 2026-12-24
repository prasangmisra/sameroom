// Introduces two copies of SameRoom to each other. It holds four small notes per
// code for up to an hour and never sees audio, addresses or keys: the notes are
// sealed with a key the two computers agree on, which this service can't work out.
//
//   PUT    /codes/K7QM/a1         the producer opens a code, gets a token
//   PUT    /codes/K7QM/b1         the singer joins, once only, gets a token
//   PUT    /codes/K7QM/a2, b2     the sealed invite and reply, token needed
//   GET    /codes/K7QM/<note>     200 the note, 204 not there yet, 404 no such code
//   DELETE /codes/K7QM            the producer is finished with the code
//   POST   /relay                 a relay password that lasts a day
import { DurableObject } from "cloudflare:workers";

const LIFETIME = 60 * 60 * 1000;
const MAX_NOTE = 16 * 1024;
const reply = (status, body = null) =>
  new Response(body, { status, headers: { "Cache-Control": "no-store", "Content-Type": "text/plain" } });

export default {
  async fetch(request, env) {
    const path = new URL(request.url).pathname;
    const m = /^\/codes\/([0-9A-HJKMNP-TV-Z]{4})(?:\/(a1|b1|a2|b2))?$/.exec(path);
    const visitor = request.headers.get("CF-Connecting-IP") ?? "local";
    if (path === "/relay" && request.method === "POST") return relay(env, visitor);
    if (!m) return reply(404);
    const [, code, note] = m;
    const { method } = request;
    if (!(await env.ANY_LIMIT.limit({ key: visitor })).success) return reply(429);
    if (method === "PUT" && note === "b1" && !(await env.JOIN_LIMIT.limit({ key: visitor })).success) return reply(429);

    const room = env.ROOMS.get(env.ROOMS.idFromName(code));
    const token = (request.headers.get("Authorization") ?? "").replace("Bearer ", "");
    if (method === "GET" && note) {
      const { status, body } = await room.read(note);
      return reply(status, body);
    }
    if (method === "PUT" && note) {
      if (Number(request.headers.get("Content-Length") ?? Infinity) > MAX_NOTE) return reply(413);
      const text = await request.text();
      if (!text || text.length > MAX_NOTE) return reply(413);
      const { status, body } = await room.write(note, text, token);
      return reply(status, body);
    }
    if (method === "DELETE" && !note) return reply(await room.finish(token));
    return reply(405);
  },
};

// Both computers ask before connecting, with or without a code, so one of them can
// still bring the relay when the other's network blocks this service.
async function relay(env, visitor) {
  if (!env.TURN_KEY_ID || !env.TURN_KEY_TOKEN) return reply(404);
  if (!(await env.RELAY_LIMIT.limit({ key: visitor })).success) return reply(429);
  const today = env.ROOMS.get(env.ROOMS.idFromName("relay " + new Date().toISOString().slice(0, 10)));
  if (!(await today.countRelay(Number(env.RELAY_PER_DAY)))) return reply(429);
  const api = env.TURN_API ?? "https://rtc.live.cloudflare.com";
  const r = await fetch(`${api}/v1/turn/keys/${env.TURN_KEY_ID}/credentials/generate-ice-servers`, {
    method: "POST",
    headers: { Authorization: `Bearer ${env.TURN_KEY_TOKEN}`, "Content-Type": "application/json" },
    body: JSON.stringify({ ttl: 24 * 60 * 60 }),
  });
  return r.ok ? reply(200, await r.text()) : reply(502);
}

// One per code. All calls to it run one at a time.
export class Room extends DurableObject {
  async read(note) {
    const s = this.ctx.storage;
    if (!(await s.get("a1"))) return { status: 404, body: null };
    const text = await s.get(note);
    return text ? { status: 200, body: text } : { status: 204, body: null };
  }

  async write(note, text, token) {
    const s = this.ctx.storage;
    const open = await s.get("a1");
    if (note !== "a1" && !open) return { status: 404, body: null };
    if (await s.get(note)) return { status: 409, body: null };   // the code is taken or already used
    if (note === "a1" || note === "b1") {
      const mine = crypto.randomUUID();
      await s.put({ [note]: text, ["token " + note[0]]: mine });
      if (note === "a1") await s.setAlarm(Date.now() + LIFETIME);
      return { status: 201, body: mine };
    }
    if (!token || token !== (await s.get("token " + note[0]))) return { status: 403, body: null };
    await s.put(note, text);
    return { status: 201, body: null };
  }

  async finish(token) {
    if (!token || token !== (await this.ctx.storage.get("token a"))) return 403;
    await this.alarm();
    return 204;
  }

  async countRelay(limit) {
    const s = this.ctx.storage;
    const n = (await s.get("count")) ?? 0;
    if (n >= limit) return false;
    await s.put("count", n + 1);
    if (!n) await s.setAlarm(Date.now() + 48 * LIFETIME);
    return true;
  }

  async alarm() {
    await this.ctx.storage.deleteAlarm();
    await this.ctx.storage.deleteAll();
  }
}
