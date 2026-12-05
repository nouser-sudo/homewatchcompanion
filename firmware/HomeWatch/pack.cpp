#include "pack.h"
#include <FFat.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha256.h>
#include "seclog.h"    // secLogFlashReady: the same flash partition
#include "hostlink.h"  // hostLinkAlive

namespace {

const char *const PACK = "/pack.tgz", *const TMP = "/pack.tmp", *const META = "/pack.json";
constexpr size_t PUT_MAX = 300;     // bytes per "@packput" line (the board reads lines of up to 511 characters)
constexpr size_t RAW_LINE = 3072;   // bytes per "@pack" line sent back (4096 base64 characters)
constexpr uint32_t MAX_SIZE = 6u * 1024 * 1024;
constexpr uint32_t HINT_MS = 15000;

struct Meta {
  uint32_t size = 0;
  char sha[65] = "", commit[24] = "", date[24] = "";
};
Meta meta;
bool metaLoaded = false;

// receiving (from the PC that has the project)
File up;
Meta upMeta;
uint32_t upNext = 0, upBytes = 0;

// sending ("pack get")
File down;
uint32_t downLine = 0, downLines = 0, downProgressMs = 0;
bool streaming = false;
uint32_t lastHintMs = 0;

uint32_t lineCount() { return (meta.size + RAW_LINE - 1) / RAW_LINE; }

void loadMeta() {
  if (metaLoaded || !secLogFlashReady()) return;
  metaLoaded = true;
  File f = FFat.open(META, "r");
  if (!f) return;
  JsonDocument d;
  bool bad = deserializeJson(d, f) != DeserializationError::Ok;
  f.close();
  if (bad || !FFat.exists(PACK)) return;
  meta.size = d["size"] | 0;
  strlcpy(meta.sha, d["sha"] | "", sizeof meta.sha);
  strlcpy(meta.commit, d["commit"] | "", sizeof meta.commit);
  strlcpy(meta.date, d["date"] | "", sizeof meta.date);
}

void saveMeta() {
  File f = FFat.open(META, "w");
  if (!f) return;
  f.printf("{\"size\":%lu,\"sha\":\"%s\",\"commit\":\"%s\",\"date\":\"%s\"}", (unsigned long)meta.size, meta.sha,
           meta.commit, meta.date);
  f.close();
}

void ack(uint32_t n) { Serial.printf("@packack {\"n\":%lu}\n", (unsigned long)n); }
void done(bool ok, const char *why) {
  Serial.printf("@packdone {\"ok\":%d,\"why\":\"%s\"}\n", ok ? 1 : 0, why);
  if (!ok) Serial.printf("[pack] upload failed: %s\n", why);
}

// Only printable, quote-free text into our JSON.
void safeCopy(char *out, size_t n, const char *s) {
  size_t i = 0;
  for (; s && *s && i + 1 < n; s++)
    if (*s >= 0x20 && *s < 0x7F && *s != '"' && *s != '\\') out[i++] = *s;
  out[i] = 0;
}

bool fileSha(const char *path, char out[65], uint32_t &size) {
  File f = FFat.open(path, "r");
  if (!f) return false;
  mbedtls_sha256_context c;
  mbedtls_sha256_init(&c);
  mbedtls_sha256_starts_ret(&c, 0);
  static uint8_t buf[4096];
  size = 0;
  for (;;) {
    int n = f.read(buf, sizeof buf);
    if (n <= 0) break;
    mbedtls_sha256_update_ret(&c, buf, n);
    size += n;
  }
  f.close();
  uint8_t h[32];
  mbedtls_sha256_finish_ret(&c, h);
  mbedtls_sha256_free(&c);
  for (int i = 0; i < 32; i++) snprintf(out + i * 2, 3, "%02x", h[i]);
  return true;
}

void printInfo() {
  loadMeta();
  Serial.printf("@packinfo {\"size\":%lu,\"sha\":\"%s\",\"commit\":\"%s\",\"date\":\"%s\",\"lines\":%lu,\"piece\":%u}\n",
                (unsigned long)meta.size, meta.sha, meta.commit, meta.date, (unsigned long)lineCount(), (unsigned)RAW_LINE);
}

void printHelp() {
  loadMeta();
  if (!meta.size) {
    Serial.println("[pack] No setup pack on this board yet. The PC that has the HomeWatch project puts it here:");
    Serial.println("[pack]   powershell -ExecutionPolicy Bypass -File tools\\hw.ps1 pack");
    return;
  }
  Serial.printf("[pack] HomeWatch setup pack: homewatch-pack.tar.gz, %lu bytes, commit %s (%s), sha256 %s\n",
                (unsigned long)meta.size, meta.commit, meta.date, meta.sha);
  Serial.println("[pack] It holds the HomeWatch project (firmware source, PC companion, tools, README.md, SETUP.md,");
  Serial.println("[pack] CLAUDE.md) and its git history. No passwords.");
  Serial.println("[pack] Easiest: send \"pack script\" and save the PowerShell script it prints, then run it.");
  Serial.println("[pack] Or by hand: send \"pack get\". The board answers \"@pack begin <bytes> <sha256> <pieces>\",");
  Serial.printf("[pack] then \"@pack <i> <base64>\" for i = 0 .. pieces-1 (%u bytes each, the last one shorter),\n",
                (unsigned)RAW_LINE);
  Serial.println("[pack] then \"@pack end\". Other lines may come in between: skip them. \"pack get <i>\" starts at piece i.");
  Serial.println("[pack] Join the pieces, check the sha256, save as homewatch-pack.tar.gz, unpack it with tar -xzf");
  Serial.println("[pack] (it makes a HomeWatch folder), and follow HomeWatch\\SETUP.md.");
  Serial.println("[pack] The port: 115200 baud, lines end in \\n; keep DTR and RTS off (RTS holds the board in reset);");
  Serial.println("[pack] close the HomeWatch companion or anything else using the port first.");
}

// Saved as pull-pack.ps1 on the new PC. Windows PowerShell 5.1 and later.
const char PULL_SCRIPT[] = R"PS(# HomeWatch: copies the setup pack off the board and unpacks it.
# Save as pull-pack.ps1, then:  powershell -ExecutionPolicy Bypass -File pull-pack.ps1
#   -Port COM3     the board's port (default: tries each one)
#   -Out <folder>  where to unpack (default: Documents\ESP32, which gets Documents\ESP32\HomeWatch)
# First close the HomeWatch companion and anything else using the board's port.
param([string]$Port = '', [string]$Out = (Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'ESP32'))
$ErrorActionPreference = 'Stop'
function Open-Board([string]$Name) {
  $sp = New-Object IO.Ports.SerialPort $Name, 115200
  $sp.DtrEnable = $false; $sp.RtsEnable = $false   # RTS high would hold the board in reset
  $sp.NewLine = "`n"; $sp.ReadTimeout = 3000; $sp.WriteTimeout = 2000; $sp.ReadBufferSize = 4194304
  $sp.Open()
  $sp
}
function Read-Line($sp) { try { $sp.ReadLine().TrimEnd("`r") } catch [TimeoutException] { $null } }
$board = $null; $meta = $null
$names = if ($Port) { @($Port) } else { [IO.Ports.SerialPort]::GetPortNames() }
foreach ($n in $names) {
  try { $sp = Open-Board $n } catch { continue }
  $sp.DiscardInBuffer(); $sp.Write("pack info`n")
  $end = (Get-Date).AddSeconds(4)
  while (-not $meta -and (Get-Date) -lt $end) {
    $l = Read-Line $sp
    if ($l -and $l.StartsWith('@packinfo ')) { $meta = $l.Substring(10) | ConvertFrom-Json }
  }
  if ($meta) { $board = $sp; $Port = $n; break }
  $sp.Close()
}
if (-not $board) { throw 'No HomeWatch board answered. Is it plugged in, and is nothing else (the HomeWatch companion, Arduino IDE, a serial monitor) using its port?' }
if (-not $meta.size) { $board.Close(); throw 'The board has no setup pack yet.' }
Write-Output "HomeWatch board on ${Port}: setup pack of $($meta.size) bytes, commit $($meta.commit) ($($meta.date))."
$count = [int]$meta.lines; $piece = [int]$meta.piece
$parts = New-Object 'string[]' $count
$have = 0
for ($try = 1; $try -le 5 -and $have -lt $count; $try++) {
  $from = 0
  while ($from -lt $count -and $parts[$from]) { $from++ }
  $board.Write("pack get $from`n")
  while ($true) {
    $l = Read-Line $board
    if ($null -eq $l -or $l -eq '@pack end') { break }
    if ($l -match '^@pack (\d+) ([A-Za-z0-9+/=]+)$') {
      $i = [int]$Matches[1]
      $bytes = if ($i -eq $count - 1) { $meta.size - $piece * $i } else { $piece }
      $want = 4 * [Math]::Ceiling($bytes / 3)
      if ($i -lt $count -and -not $parts[$i] -and $Matches[2].Length -eq $want) { $parts[$i] = $Matches[2]; $have++ }
    }
  }
  Write-Output "  $have of $count pieces"
}
$board.Close()
if ($have -lt $count) { throw "Only $have of $count pieces arrived. Run it again." }
$ms = New-Object IO.MemoryStream
foreach ($p in $parts) { $b = [Convert]::FromBase64String($p); $ms.Write($b, 0, $b.Length) }
New-Item -ItemType Directory -Force $Out | Out-Null
$file = Join-Path $Out 'homewatch-pack.tar.gz'
[IO.File]::WriteAllBytes($file, $ms.ToArray())
$sha = (Get-FileHash $file -Algorithm SHA256).Hash.ToLower()
if ($sha -ne $meta.sha) { throw "The copy doesn't match the board's checksum. Run it again." }
& (Join-Path $env:SystemRoot 'System32\tar.exe') -xzf $file -C $Out
if ($LASTEXITCODE) { throw "Unpacking failed (tar exit $LASTEXITCODE)." }
Write-Output "Unpacked into $Out. Next: read $(Join-Path $Out 'HomeWatch\SETUP.md')."
)PS";

void printScript() {
  Serial.println("----- pull-pack.ps1 (save everything between these two lines) -----");
  Serial.print(PULL_SCRIPT);
  Serial.println("----- end of pull-pack.ps1 -----");
}

void startStream(uint32_t from) {
  loadMeta();
  if (!meta.size) {
    printHelp();
    return;
  }
  if (down) down.close();
  down = FFat.open(PACK, "r");
  if (!down) {
    Serial.println("[pack] couldn't open the pack");
    return;
  }
  downLines = lineCount();
  downLine = min(from, downLines);
  downProgressMs = millis();
  streaming = true;
  Serial.printf("@pack begin %lu %s %lu\n", (unsigned long)meta.size, meta.sha, (unsigned long)downLines);
}

void streamSome(uint32_t now) {
  static uint8_t raw[RAW_LINE];
  static char line[RAW_LINE / 3 * 4 + 32];
  // Only as much as the USB buffer takes right now: a full buffer would drop bytes.
  for (int k = 0; k < 4 && downLine < downLines; k++) {
    if (Serial.availableForWrite() < (int)sizeof line) break;
    down.seek(downLine * RAW_LINE);
    int n = down.read(raw, RAW_LINE);
    if (n <= 0) break;
    int head = snprintf(line, sizeof line, "@pack %lu ", (unsigned long)downLine);
    size_t olen = 0;
    mbedtls_base64_encode((unsigned char *)line + head, sizeof line - head - 2, &olen, raw, n);
    line[head + olen] = '\n';
    Serial.write((const uint8_t *)line, head + olen + 1);
    downLine++;
    downProgressMs = now;
  }
  if (downLine >= downLines) {
    Serial.println("@pack end");
    down.close();
    streaming = false;
    Serial.printf("[pack] sent %lu pieces\n", (unsigned long)downLines);
  } else if (now - downProgressMs > 10000) {  // nobody is reading
    down.close();
    streaming = false;
    Serial.println("[pack] stopped sending: nothing read it for 10 s");
  }
}

}  // namespace

void packHandle(const char *kind, JsonDocument &d) {
  if (!secLogFlashReady()) {
    done(false, "the flash isn't ready yet");
    return;
  }
  loadMeta();
  if (!strcmp(kind, "begin")) {
    if (up) up.close();
    if (streaming) down.close(), streaming = false;
    upMeta = Meta();
    upMeta.size = d["size"] | 0;
    safeCopy(upMeta.sha, sizeof upMeta.sha, d["sha"] | "");
    safeCopy(upMeta.commit, sizeof upMeta.commit, d["commit"] | "");
    safeCopy(upMeta.date, sizeof upMeta.date, d["date"] | "");
    if (!upMeta.size || upMeta.size > MAX_SIZE || strlen(upMeta.sha) != 64) {
      done(false, "bad size or checksum");
      return;
    }
    FFat.remove(TMP);
    if (FFat.freeBytes() < upMeta.size + 65536) {  // no room for old and new: the old one goes first
      FFat.remove(PACK);
      FFat.remove(META);
      meta = Meta();
    }
    if (FFat.freeBytes() < upMeta.size + 65536) {
      done(false, "not enough room in the flash");
      return;
    }
    up = FFat.open(TMP, "w");
    if (!up) {
      done(false, "couldn't create the file");
      return;
    }
    upNext = upBytes = 0;
    Serial.printf("[pack] receiving %lu bytes, commit %s\n", (unsigned long)upMeta.size, upMeta.commit);
    ack(0);
  } else if (!strcmp(kind, "put")) {
    if (!up) {
      done(false, "no upload under way");
      return;
    }
    uint32_t n = d["n"] | 0xFFFFFFFFu;
    if (n != upNext) {  // a line went missing: say where to go on from
      ack(upNext);
      return;
    }
    const char *b64 = d["d"] | "";
    uint8_t raw[PUT_MAX + 4];
    size_t got = 0;
    if (mbedtls_base64_decode(raw, sizeof raw, &got, (const uint8_t *)b64, strlen(b64)) != 0 || !got ||
        upBytes + got > upMeta.size) {
      ack(upNext);
      return;
    }
    if (up.write(raw, got) != got) {
      up.close();
      done(false, "writing to the flash failed");
      return;
    }
    upBytes += got;
    upNext++;
    ack(upNext);
  } else if (!strcmp(kind, "end")) {
    if (!up) {
      done(false, "no upload under way");
      return;
    }
    up.close();
    char sha[65];
    uint32_t size = 0;
    if (!fileSha(TMP, sha, size) || size != upMeta.size || strcmp(sha, upMeta.sha)) {
      FFat.remove(TMP);
      done(false, "the checksum doesn't match");
      return;
    }
    FFat.remove(PACK);
    if (!FFat.rename(TMP, PACK)) {
      done(false, "couldn't rename the file");
      return;
    }
    meta = upMeta;
    saveMeta();
    Serial.printf("[pack] stored the setup pack: %lu bytes, commit %s (%s); flash free %lu KB\n", (unsigned long)meta.size,
                  meta.commit, meta.date, (unsigned long)(FFat.freeBytes() / 1024));
    done(true, "");
  }
}

void packCommand(const char *arg) {
  while (arg && *arg == ' ') arg++;
  if (!secLogFlashReady()) {
    Serial.println("[pack] the flash isn't ready yet; try again in a few seconds");
    return;
  }
  if (!arg || !*arg) printHelp();
  else if (!strcmp(arg, "info")) printInfo();
  else if (!strncmp(arg, "get", 3)) startStream(arg[3] ? strtoul(arg + 3, nullptr, 10) : 0);
  else if (!strcmp(arg, "script")) printScript();
  else printHelp();
}

void packService(uint32_t now) {
  if (streaming) {
    streamSome(now);
    return;
  }
  if (now - lastHintMs < HINT_MS || now < 20000 || hostLinkAlive(now) || !secLogFlashReady()) return;
  lastHintMs = now;
  loadMeta();
  if (meta.size)
    Serial.printf("[homewatch] This board carries the HomeWatch setup pack (commit %s, %lu KB). Send \"pack\" "
                  "and a newline for how to copy it to this PC.\n",
                  meta.commit, (unsigned long)(meta.size / 1024));
}
