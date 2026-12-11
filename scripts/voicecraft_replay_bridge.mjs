#!/usr/bin/env node
// Тестовый и вспомогательный UDP-мост VoiceCraft -> BedrockReplay (127.0.0.1:24455).
// Использование:
//   node scripts/voicecraft_replay_bridge.mjs ping
//   node scripts/voicecraft_replay_bridge.mjs stream <ник_игрока> <файл.wav> [хост=127.0.0.1] [порт=24455]

import dgram from "node:dgram";
import fs from "node:fs";

const [, , cmd, arg1, arg2, host = "127.0.0.1", portStr = "24455"] = process.argv;
const port = Number(portStr) || 24455;

if (cmd === "ping") {
  const sock = dgram.createSocket("udp4");
  const timer = setTimeout(() => {
    console.error("Нет ответа от BedrockReplay на", `${host}:${port}`);
    sock.close();
    process.exit(1);
  }, 1500);
  sock.on("message", (msg) => {
    clearTimeout(timer);
    if (msg.length >= 16 && msg.subarray(0, 4).toString("ascii") === "VCRS") {
      const states = ["Ожидание", "Идёт запись", "Пауза"];
      console.log(
        `BedrockReplay отвечает: статус=${states[msg[4]] ?? msg[4]}, спикеров=${msg.readUInt16LE(6)}, тик=${msg.readUInt32LE(8)}, частота=${msg.readUInt32LE(12)} Гц`
      );
    }
    sock.close();
  });
  sock.send(Buffer.from("VCRQ", "ascii"), port, host);
} else if (cmd === "stream" && arg1 && arg2) {
  const wav = fs.readFileSync(arg2);
  if (wav.subarray(0, 4).toString("ascii") !== "RIFF" || wav.subarray(8, 12).toString("ascii") !== "WAVE") {
    throw new Error("Ожидается корректный 16-бит PCM WAV файл");
  }
  let pos = 12, sampleRate = 48000, channels = 1, bits = 16, data = null;
  while (pos + 8 <= wav.length) {
    const id = wav.subarray(pos, pos + 4).toString("ascii");
    const sz = wav.readUInt32LE(pos + 4);
    pos += 8;
    if (id === "fmt ") {
      channels = wav.readUInt16LE(pos + 2);
      sampleRate = wav.readUInt32LE(pos + 4);
      bits = wav.readUInt16LE(pos + 14);
    } else if (id === "data") {
      data = wav.subarray(pos, pos + sz);
    }
    pos += sz + (sz & 1);
  }
  if (!data || bits !== 16) throw new Error("Поддерживается 16-бит PCM WAV");
  const totalFrames = Math.floor(data.length / (2 * channels));
  const mono = new Int16Array(totalFrames);
  for (let i = 0; i < totalFrames; i++) {
    let sum = 0;
    for (let c = 0; c < channels; c++) sum += data.readInt16LE((i * channels + c) * 2);
    mono[i] = Math.round(sum / channels);
  }
  const nameBuf = Buffer.from(arg1, "utf8");
  const frameSamples = Math.max(160, Math.round(sampleRate * 0.02));
  const sock = dgram.createSocket("udp4");
  let offset = 0, seq = 0;
  const iv = setInterval(() => {
    if (offset >= mono.length) {
      clearInterval(iv);
      sock.close();
      console.log(`Отправка завершена (${seq} пакетов)`);
      return;
    }
    const count = Math.min(frameSamples, mono.length - offset);
    const pkt = Buffer.alloc(19 + nameBuf.length + count * 2);
    pkt.write("VCRV", 0, 4, "ascii");
    pkt[4] = 1;
    pkt[5] = 1; // Spatial3D + int16
    pkt.writeUInt16LE(sampleRate, 6);
    pkt.writeUInt32LE(++seq, 8);
    pkt.writeUInt16LE(0, 12);
    pkt.writeUInt16LE(48, 14);
    pkt[16] = nameBuf.length;
    pkt.writeUInt16LE(count, 17);
    nameBuf.copy(pkt, 19);
    for (let i = 0; i < count; i++) pkt.writeInt16LE(mono[offset + i], 19 + nameBuf.length + i * 2);
    sock.send(pkt, port, host);
    offset += count;
  }, 20);
} else {
  console.log("Использование:\n  node scripts/voicecraft_replay_bridge.mjs ping\n  node scripts/voicecraft_replay_bridge.mjs stream <ник> <file.wav>");
}
