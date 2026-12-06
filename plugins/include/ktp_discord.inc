/**
 * KTP Discord Integration - Shared Include File
 *
 * Provides standardized Discord webhook functionality for all KTP plugins.
 * Uses discord.ini for configuration and AMXX curl module for HTTP requests.
 *
 * AUTHOR: Nein_
 * VERSION: 1.3.7
 * DATE: 2026-12-05
 * GITHUB: https://github.com/KTP-Community
 *
 * CHANGELOG:
 * v1.3.7 (2026-12-05)
 *   * CHANGED: certificates are verified. Both senders set VERIFYPEER 1 and
 *     VERIFYHOST 2 instead of VERIFYPEER 0, so X-Relay-Auth no longer goes
 *     over TLS that accepts any certificate. Needs amxxcurl 1.4.0-ktp or later
 *     on the instance: the older module has no usable CA bundle and fails
 *     every request with curl code 77.
 *   * FIXED: a perform that did not start leaked the handle and, for the
 *     prewarm, burned the once-per-process latch. The non-zero return is now
 *     logged, the handle freed and the latch re-opened. Older modules always
 *     return 0, so this is inert on them.
 *
 * v1.3.6 (2026-07-06)
 *   * FIXED: escape stripped every byte >= 128, mangling non-ASCII player
 *     names (Cyrillic/CJK/accents) in every audit embed fleet-wide. Valid
 *     UTF-8 sequences now pass through (JSON strings are UTF-8); malformed
 *     high bytes (e.g. Windows-1252 from old clients) are dropped so they
 *     can't invalidate the whole payload.
 *   * FIXED: ktp_discord_init_headers freed the previous slist before
 *     rebuilding — but load_config re-runs every map change in extension
 *     mode, so a request in flight across a changelevel held the freed
 *     list (the KTPHLTVRecorder v1.5.0 UAF class). The old list is now
 *     deliberately leaked (two small headers per map change, cleared by
 *     the nightly restart).
 *   * FIXED: KTP_DISCORD_VERSION said 1.3.4 while the changelog was at
 *     1.3.5 (constant is identification-only, nothing reads it).
 *
 * v1.3.5 (2026-04-13)
 *   * FIXED: 164ms spike on first Discord request — new curl handle created per request
 *     triggered DNS + TLS handshake every time. Added CONNECTTIMEOUT (2s),
 *     TCP_KEEPALIVE, and DNS_CACHE_TIMEOUT (5min) to curl options.
 *   + ADDED: ktp_discord_prewarm() — fires /health GET at config load to
 *     establish TLS connection before any admin action needs it.
 *
 * v1.3.4 (2026-03-12)
 *   * FIXED: Embed description truncated to 383 chars — escapedDesc[384] local buffer too small
 *   * CHANGED: Embed functions now use global g_ktpDiscordEscapedBuf[2200] for description
 *   * CHANGED: g_ktpDiscordPayloadBuf increased from 1024 to 3072 for full embed payloads
 *
 * v1.3.3 (2026-03-01)
 *   * FIXED: Removed Pawn WRITEFUNCTION discard callback — fails under memory pressure (curl error 23)
 *   * CHANGED: Let KTPAmxxCurl module auto-buffer responses in C++ (no callback needed)
 *
 * v1.3.2 (2026-02-25)
 *   * FIXED: Duplicate audit messages when discord_channel_id_admin matches an audit channel ID
 *   + ADDED: Audit channel dedup — same channel ID is never added twice to audit array
 *   - REMOVED: g_ktpDiscordTempFile dead code (unused since v1.1.0)
 *   * CHANGED: containi → contain for audit key matching (keys already lowercased)
 *
 * v1.3.1 (2026-02-19)
 *   * FIXED: Curl response bodies (relay error messages) no longer dumped to server console
 *   + ADDED: CURLOPT_WRITEFUNCTION discard callback suppresses HTTP response output
 *
 * v1.3.0 (2026-02-19)
 *   * FIXED: Shared curl headers use-after-free — headers now created once at config load
 *   * FIXED: Per-request header free/create cycle eliminated (same bug as KTPHLTVRecorder v1.5.1)
 *   * FIXED: Multi-audit-channel sends no longer corrupt headers for concurrent curl handles
 *
 * v1.2.0 (2026-01-06)
 *   + ADDED: KTP_DISCORD_CHANNEL_DRAFT channel type for draft matches
 *   + ADDED: discord_channel_id_draft config key
 *
 * v1.1.0 (2025-12-21)
 *   * FIXED: Use AMXX curl module instead of server_cmd() which can't execute shell commands
 *   * REQUIRES: curl module (curl_amxx.so / curl_amxx.dll)
 *
 * ========== USAGE ==========
 * #include <ktp_discord>
 *
 * In plugin_cfg():
 *   ktp_discord_load_config();
 *
 * To send messages:
 *   ktp_discord_send("Hello World");  // Default channel
 *   ktp_discord_send_to(KTP_DISCORD_CHANNEL_AUDIT, "Audit message");
 *   ktp_discord_send_embed(title, description, color);
 *
 * ========== CONFIGURATION ==========
 * File: <configsdir>/discord.ini
 *
 * Required keys:
 *   discord_relay_url=https://your-relay.example.com/reply
 *     (full endpoint — the include POSTs to this URL verbatim, and the
 *      prewarm assumes the /reply suffix)
 *   discord_auth_secret=your_secret_here
 *   discord_channel_id=default_channel_id
 *
 * Optional channel keys:
 *   discord_channel_id_audit=audit_channel_id
 *   discord_channel_id_audit_competitive=competitive_audit_channel
 *   discord_channel_id_audit_12man=12man_audit_channel
 *   discord_channel_id_audit_scrim=scrim_audit_channel
 *   discord_channel_id_12man=12man_channel
 *   discord_channel_id_scrim=scrim_channel
 *   discord_channel_id_draft=draft_channel
 *   discord_channel_id_admin=admin_channel
 */

#if defined _ktp_discord_included
    #endinput
#endif
#define _ktp_discord_included

// Requires amxmisc for get_configsdir()
#if !defined _amxmisc_included
    #include <amxmisc>
#endif

// Requires curl module for HTTP requests
#if !defined _curl_included
    #include <curl>
#endif

// Note: Not using #pragma semicolon 1 to maintain compatibility with plugins
// that don't use semicolons. The include itself uses semicolons consistently.

// ============================================================================
// CONSTANTS
// ============================================================================

// NOTE: nothing reads this constant at runtime — it exists so bundled
// copies of the include can be identified; keep it matching the changelog.
#define KTP_DISCORD_VERSION "1.3.7"

// Channel types
#define KTP_DISCORD_CHANNEL_DEFAULT     0   // Main channel (discord_channel_id)
#define KTP_DISCORD_CHANNEL_AUDIT       1   // Audit channel(s)
#define KTP_DISCORD_CHANNEL_12MAN       2   // 12-man match channel
#define KTP_DISCORD_CHANNEL_SCRIM       3   // Scrim channel
#define KTP_DISCORD_CHANNEL_ADMIN       4   // Admin channel
#define KTP_DISCORD_CHANNEL_DRAFT       5   // Draft match channel

// Maximum audit channels (for multi-channel audit support)
#define KTP_DISCORD_MAX_AUDIT_CHANNELS  10

// Embed colors (decimal values)
#define KTP_DISCORD_COLOR_RED       16711680    // 0xFF0000 - Errors, bans
#define KTP_DISCORD_COLOR_ORANGE    16750848    // 0xFFA500 - Warnings, kicks
#define KTP_DISCORD_COLOR_GREEN     65280       // 0x00FF00 - Success
#define KTP_DISCORD_COLOR_BLUE      3447003     // 0x3498DB - Info
#define KTP_DISCORD_COLOR_PURPLE    10181046    // 0x9B59B6 - Special

// ============================================================================
// GLOBAL STORAGE
// ============================================================================

// Discord configuration (loaded from INI)
new g_ktpDiscordRelayUrl[256];
new g_ktpDiscordAuthSecret[128];
new g_ktpDiscordChannelDefault[64];
new g_ktpDiscordChannel12man[64];
new g_ktpDiscordChannelScrim[64];
new g_ktpDiscordChannelAdmin[64];
new g_ktpDiscordChannelDraft[64];

// Audit channels array (supports multiple)
new g_ktpDiscordAuditChannels[KTP_DISCORD_MAX_AUDIT_CHANNELS][64];
new g_ktpDiscordAuditChannelCount = 0;

// Config state
new bool:g_ktpDiscordEnabled = false;

// (g_ktpDiscordTempFile removed in v1.3.2 — was unused since v1.1.0)

// Curl state
new curl_slist:g_ktpDiscordCurlHeaders = SList_Empty;
new bool:g_ktpDiscordPrewarmed = false;   // once-per-process TLS prewarm latch
new g_ktpDiscordAuthHeader[192];

// Reusable buffers (to avoid stack overflow)
new g_ktpDiscordEscapedBuf[2200];
new g_ktpDiscordPayloadBuf[3072];

// ============================================================================
// CONFIGURATION LOADING
// ============================================================================

/**
 * Internal: Add a channel to the audit array if not already present and not full.
 * Returns true if added, false if duplicate or full.
 */
stock bool:_ktp_discord_audit_add(const channelId[])
{
    if (g_ktpDiscordAuditChannelCount >= KTP_DISCORD_MAX_AUDIT_CHANNELS) return false;

    // Check for duplicate
    for (new i = 0; i < g_ktpDiscordAuditChannelCount; i++) {
        if (equal(g_ktpDiscordAuditChannels[i], channelId)) return false;
    }

    copy(g_ktpDiscordAuditChannels[g_ktpDiscordAuditChannelCount], 63, channelId);
    g_ktpDiscordAuditChannelCount++;
    return true;
}

/**
 * Load Discord configuration from discord.ini
 * Call this in plugin_cfg() after configs are loaded
 *
 * @return      true if configuration loaded successfully, false otherwise
 */
stock bool:ktp_discord_load_config()
{
    // Reset state
    g_ktpDiscordRelayUrl[0] = EOS;
    g_ktpDiscordAuthSecret[0] = EOS;
    g_ktpDiscordChannelDefault[0] = EOS;
    g_ktpDiscordChannel12man[0] = EOS;
    g_ktpDiscordChannelScrim[0] = EOS;
    g_ktpDiscordChannelAdmin[0] = EOS;
    g_ktpDiscordChannelDraft[0] = EOS;
    g_ktpDiscordAuditChannelCount = 0;
    g_ktpDiscordEnabled = false;

    for (new i = 0; i < KTP_DISCORD_MAX_AUDIT_CHANNELS; i++) {
        g_ktpDiscordAuditChannels[i][0] = EOS;
    }

    // Build path to discord.ini
    new configsDir[128], path[192];
    get_configsdir(configsDir, charsmax(configsDir));
    formatex(path, charsmax(path), "%s/discord.ini", configsDir);

    // Open config file
    new fp = fopen(path, "rt");
    if (!fp) {
        log_amx("[KTP Discord] Config not found: %s", path);
        return false;
    }

    new line[256], key[64], val[192];
    new loadedCount = 0;

    while (!feof(fp)) {
        fgets(fp, line, charsmax(line));
        trim(line);

        // Skip empty lines and comments
        if (!line[0] || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '/' && line[1] == '/') continue;

        // Find equals sign
        new eq = contain(line, "=");
        if (eq <= 0) continue;

        // Extract key and value
        copy(key, min(eq, charsmax(key)), line);
        trim(key);

        // Convert key to lowercase for consistent matching
        for (new k = 0; key[k]; k++) {
            key[k] = tolower(key[k]);
        }

        copy(val, charsmax(val), line[eq + 1]);
        trim(val);

        if (!key[0] || !val[0]) continue;

        // Parse known keys
        if (equal(key, "discord_relay_url")) {
            copy(g_ktpDiscordRelayUrl, charsmax(g_ktpDiscordRelayUrl), val);
            loadedCount++;
        }
        else if (equal(key, "discord_auth_secret")) {
            copy(g_ktpDiscordAuthSecret, charsmax(g_ktpDiscordAuthSecret), val);
            loadedCount++;
        }
        else if (equal(key, "discord_channel_id")) {
            copy(g_ktpDiscordChannelDefault, charsmax(g_ktpDiscordChannelDefault), val);
            loadedCount++;
        }
        else if (equal(key, "discord_channel_id_12man")) {
            copy(g_ktpDiscordChannel12man, charsmax(g_ktpDiscordChannel12man), val);
            loadedCount++;
        }
        else if (equal(key, "discord_channel_id_scrim")) {
            copy(g_ktpDiscordChannelScrim, charsmax(g_ktpDiscordChannelScrim), val);
            loadedCount++;
        }
        else if (equal(key, "discord_channel_id_draft")) {
            copy(g_ktpDiscordChannelDraft, charsmax(g_ktpDiscordChannelDraft), val);
            loadedCount++;
        }
        else if (equal(key, "discord_channel_id_admin")) {
            copy(g_ktpDiscordChannelAdmin, charsmax(g_ktpDiscordChannelAdmin), val);
            // Also add to audit channels (if not already present)
            if (_ktp_discord_audit_add(val)) {
                // added
            }
            loadedCount++;
        }
        // Collect all audit channel variants
        else if (contain(key, "discord_channel_id_audit") != -1) {
            if (_ktp_discord_audit_add(val)) {
                loadedCount++;
            }
        }
    }
    fclose(fp);

    // Check if we have minimum required config
    if (g_ktpDiscordRelayUrl[0] && g_ktpDiscordAuthSecret[0] &&
        (g_ktpDiscordChannelDefault[0] || g_ktpDiscordAuditChannelCount > 0)) {
        g_ktpDiscordEnabled = true;

        // Initialize persistent curl headers (created once, reused for all requests)
        ktp_discord_init_headers();

        // Pre-warm TLS connection to avoid 164ms handshake spike on first admin action
        ktp_discord_prewarm();

        log_amx("[KTP Discord] Loaded %d keys, %d audit channels from %s",
                loadedCount, g_ktpDiscordAuditChannelCount, path);
        return true;
    }

    log_amx("[KTP Discord] Missing required config (url=%d, auth=%d, channel=%d)",
            g_ktpDiscordRelayUrl[0] ? 1 : 0,
            g_ktpDiscordAuthSecret[0] ? 1 : 0,
            (g_ktpDiscordChannelDefault[0] || g_ktpDiscordAuditChannelCount > 0) ? 1 : 0);
    return false;
}

// ============================================================================
// CHANNEL SELECTION
// ============================================================================

/**
 * Get channel ID for a specific channel type
 *
 * @param channelType   Channel type constant (KTP_DISCORD_CHANNEL_*)
 * @param output        Buffer to store channel ID
 * @param maxlen        Maximum buffer length
 * @return              true if channel found, false otherwise
 */
stock bool:ktp_discord_get_channel(channelType, output[], maxlen)
{
    output[0] = EOS;

    switch (channelType) {
        case KTP_DISCORD_CHANNEL_DEFAULT: {
            if (g_ktpDiscordChannelDefault[0]) {
                copy(output, maxlen, g_ktpDiscordChannelDefault);
                return true;
            }
        }
        case KTP_DISCORD_CHANNEL_12MAN: {
            if (g_ktpDiscordChannel12man[0]) {
                copy(output, maxlen, g_ktpDiscordChannel12man);
                return true;
            }
            // Fall back to default
            if (g_ktpDiscordChannelDefault[0]) {
                copy(output, maxlen, g_ktpDiscordChannelDefault);
                return true;
            }
        }
        case KTP_DISCORD_CHANNEL_SCRIM: {
            if (g_ktpDiscordChannelScrim[0]) {
                copy(output, maxlen, g_ktpDiscordChannelScrim);
                return true;
            }
            // Fall back to default
            if (g_ktpDiscordChannelDefault[0]) {
                copy(output, maxlen, g_ktpDiscordChannelDefault);
                return true;
            }
        }
        case KTP_DISCORD_CHANNEL_DRAFT: {
            if (g_ktpDiscordChannelDraft[0]) {
                copy(output, maxlen, g_ktpDiscordChannelDraft);
                return true;
            }
            // No fallback - draft requires explicit channel
            return false;
        }
        case KTP_DISCORD_CHANNEL_ADMIN: {
            if (g_ktpDiscordChannelAdmin[0]) {
                copy(output, maxlen, g_ktpDiscordChannelAdmin);
                return true;
            }
        }
        case KTP_DISCORD_CHANNEL_AUDIT: {
            // Return first audit channel (use ktp_discord_send_audit for all)
            if (g_ktpDiscordAuditChannelCount > 0) {
                copy(output, maxlen, g_ktpDiscordAuditChannels[0]);
                return true;
            }
        }
    }

    return false;
}

// ============================================================================
// JSON ESCAPING
// ============================================================================

/**
 * Escape a string for JSON embedding.
 *
 * Valid UTF-8 passes through with RFC 3629 strict validation (overlongs,
 * surrogates, and > U+10FFFF are rejected); malformed bytes are dropped, and
 * a partial multi-byte sequence is never emitted at truncation. JSON control
 * characters are backslash-escaped.
 *
 * @param input     Input string to escape
 * @param output    Buffer for escaped output
 * @param maxlen    Maximum output buffer length
 */
stock ktp_discord_escape_json(const input[], output[], maxlen)
{
    new outPos = 0;

    for (new i = 0; input[i] && outPos < maxlen - 2; i++) {
        switch (input[i]) {
            case '"': {
                if (outPos < maxlen - 2) {
                    output[outPos++] = 92;  // backslash
                    output[outPos++] = '"';
                }
            }
            case 92: {  // backslash
                if (outPos < maxlen - 2) {
                    output[outPos++] = 92;
                    output[outPos++] = 92;
                }
            }
            case 10: {  // newline
                if (outPos < maxlen - 2) {
                    output[outPos++] = 92;
                    output[outPos++] = 'n';
                }
            }
            case 13: {  // carriage return
                if (outPos < maxlen - 2) {
                    output[outPos++] = 92;
                    output[outPos++] = 'r';
                }
            }
            case 9: {   // tab
                if (outPos < maxlen - 2) {
                    output[outPos++] = 92;
                    output[outPos++] = 't';
                }
            }
            default: {
                new ch = input[i];
                if (ch >= 32 && ch < 127) {
                    // Printable ASCII
                    output[outPos++] = ch;
                }
                else if (ch >= 194 && ch <= 244) {
                    // UTF-8 lead byte (2-4 byte sequence). JSON strings are
                    // UTF-8 — the old "printable ASCII only" filter dropped
                    // every byte >= 128, mangling non-ASCII player names in
                    // every embed. Copy the sequence only if well-formed:
                    // a stray high byte (e.g. Windows-1252 from an old
                    // client) would make the whole payload invalid UTF-8
                    // and kill the embed, so malformed bytes are dropped.
                    new seqLen = (ch >= 240) ? 4 : ((ch >= 224) ? 3 : 2);
                    // RFC 3629: four leads constrain the SECOND byte tighter
                    // than the generic 80-BF — without this, crafted names
                    // (overlongs, UTF-16 surrogates like ED A0 80, > U+10FFFF)
                    // still poison the payload. Names are attacker-controlled.
                    new lo2 = 128, hi2 = 191;
                    if (ch == 224) lo2 = 160;       // E0: second byte A0-BF
                    else if (ch == 237) hi2 = 159;  // ED: second byte 80-9F
                    else if (ch == 240) lo2 = 144;  // F0: second byte 90-BF
                    else if (ch == 244) hi2 = 143;  // F4: second byte 80-8F
                    new bool:wellFormed = true;
                    for (new k = 1; k < seqLen; k++) {
                        new cont = input[i + k];
                        if (!cont) { wellFormed = false; break; }  // EOS mid-sequence (also stops the lookahead)
                        if (k == 1) {
                            if (cont < lo2 || cont > hi2) { wellFormed = false; break; }
                        } else {
                            if (cont < 128 || cont > 191) { wellFormed = false; break; }
                        }
                    }
                    if (wellFormed && outPos + seqLen < maxlen - 1) {
                        for (new k = 0; k < seqLen; k++)
                            output[outPos++] = input[i + k];
                        i += seqLen - 1;
                    }
                    // malformed or no room: drop the lead byte only
                }
                // Everything else dropped: control chars < 32 (JSON requires
                // escaping; none belong in names), DEL, stray continuation
                // bytes 128-193, invalid leads 245-255. Cells are unsigned
                // bytes 0-255 from AMXX natives — no masking needed, and
                // masking only in this branch would diverge from the switch.
            }
        }
    }

    output[outPos] = EOS;
}

// ============================================================================
// MESSAGE SENDING
// ============================================================================

/**
 * Check if Discord is enabled and configured
 *
 * @return      true if Discord is ready to send messages
 */
stock bool:ktp_discord_is_enabled()
{
    return g_ktpDiscordEnabled;
}

/**
 * Send a simple text message to the default channel
 *
 * @param message   Message content (will be escaped automatically)
 * @return          true if message was sent, false otherwise
 */
stock bool:ktp_discord_send(const message[])
{
    return ktp_discord_send_to(KTP_DISCORD_CHANNEL_DEFAULT, message);
}

/**
 * Send a simple text message to a specific channel type
 *
 * @param channelType   Channel type (KTP_DISCORD_CHANNEL_*)
 * @param message       Message content (will be escaped automatically)
 * @return              true if message was sent, false otherwise
 */
stock bool:ktp_discord_send_to(channelType, const message[])
{
    if (!g_ktpDiscordEnabled) return false;

    new channelId[64];
    if (!ktp_discord_get_channel(channelType, channelId, charsmax(channelId))) {
        return false;
    }

    // Escape message for JSON
    ktp_discord_escape_json(message, g_ktpDiscordEscapedBuf, charsmax(g_ktpDiscordEscapedBuf));

    // Build payload (use channelId camelCase to match relay API)
    formatex(g_ktpDiscordPayloadBuf, charsmax(g_ktpDiscordPayloadBuf),
        "{^"channelId^":^"%s^",^"content^":^"%s^"}",
        channelId, g_ktpDiscordEscapedBuf);

    // Send via curl
    ktp_discord_send_raw(g_ktpDiscordPayloadBuf);
    return true;
}

/**
 * Send a message to ALL configured audit channels
 *
 * @param message   Message content (will be escaped automatically)
 * @return          Number of channels message was sent to
 */
stock ktp_discord_send_audit(const message[])
{
    if (!g_ktpDiscordEnabled || g_ktpDiscordAuditChannelCount == 0) return 0;

    // Escape message once
    ktp_discord_escape_json(message, g_ktpDiscordEscapedBuf, charsmax(g_ktpDiscordEscapedBuf));

    new sent = 0;
    for (new i = 0; i < g_ktpDiscordAuditChannelCount; i++) {
        if (!g_ktpDiscordAuditChannels[i][0]) continue;

        // Build payload for this channel (use channelId camelCase to match relay API)
        formatex(g_ktpDiscordPayloadBuf, charsmax(g_ktpDiscordPayloadBuf),
            "{^"channelId^":^"%s^",^"content^":^"%s^"}",
            g_ktpDiscordAuditChannels[i], g_ktpDiscordEscapedBuf);

        ktp_discord_send_raw(g_ktpDiscordPayloadBuf);
        sent++;
    }

    return sent;
}

/**
 * Send a Discord embed to the default channel
 *
 * @param title         Embed title
 * @param description   Embed description (supports Discord markdown)
 * @param color         Embed color (use KTP_DISCORD_COLOR_* constants)
 * @return              true if embed was sent, false otherwise
 */
stock bool:ktp_discord_send_embed(const title[], const description[], color = KTP_DISCORD_COLOR_BLUE)
{
    return ktp_discord_send_embed_to(KTP_DISCORD_CHANNEL_DEFAULT, title, description, color);
}

/**
 * Send a Discord embed to a specific channel type
 *
 * @param channelType   Channel type (KTP_DISCORD_CHANNEL_*)
 * @param title         Embed title
 * @param description   Embed description
 * @param color         Embed color
 * @return              true if embed was sent, false otherwise
 */
stock bool:ktp_discord_send_embed_to(channelType, const title[], const description[], color = KTP_DISCORD_COLOR_BLUE)
{
    if (!g_ktpDiscordEnabled) return false;

    new channelId[64];
    if (!ktp_discord_get_channel(channelType, channelId, charsmax(channelId))) {
        return false;
    }

    // Escape strings (use global buffer for description to avoid stack overflow)
    new escapedTitle[128];
    ktp_discord_escape_json(title, escapedTitle, charsmax(escapedTitle));
    ktp_discord_escape_json(description, g_ktpDiscordEscapedBuf, charsmax(g_ktpDiscordEscapedBuf));

    // Get server info for footer
    new serverName[64], mapName[32];
    get_cvar_string("hostname", serverName, charsmax(serverName));
    get_mapname(mapName, charsmax(mapName));

    new escapedServer[128];
    ktp_discord_escape_json(serverName, escapedServer, charsmax(escapedServer));

    // Build embed payload (use channelId camelCase, embeds at top level to match relay API)
    formatex(g_ktpDiscordPayloadBuf, charsmax(g_ktpDiscordPayloadBuf),
        "{^"channelId^":^"%s^",^"embeds^":[{^"title^":^"%s^",^"description^":^"%s^",^"color^":%d,^"footer^":{^"text^":^"%s - %s^"}}]}",
        channelId, escapedTitle, g_ktpDiscordEscapedBuf, color, escapedServer, mapName);

    ktp_discord_send_raw(g_ktpDiscordPayloadBuf);
    return true;
}

/**
 * Send an embed to ALL configured audit channels
 *
 * @param title         Embed title
 * @param description   Embed description
 * @param color         Embed color
 * @return              Number of channels message was sent to
 */
stock ktp_discord_send_embed_audit(const title[], const description[], color = KTP_DISCORD_COLOR_BLUE)
{
    if (!g_ktpDiscordEnabled || g_ktpDiscordAuditChannelCount == 0) return 0;

    // Escape strings once (use global buffer for description to avoid stack overflow)
    new escapedTitle[128];
    ktp_discord_escape_json(title, escapedTitle, charsmax(escapedTitle));
    ktp_discord_escape_json(description, g_ktpDiscordEscapedBuf, charsmax(g_ktpDiscordEscapedBuf));

    // Get server info
    new serverName[64], mapName[32];
    get_cvar_string("hostname", serverName, charsmax(serverName));
    get_mapname(mapName, charsmax(mapName));

    new escapedServer[128];
    ktp_discord_escape_json(serverName, escapedServer, charsmax(escapedServer));

    new sent = 0;
    for (new i = 0; i < g_ktpDiscordAuditChannelCount; i++) {
        if (!g_ktpDiscordAuditChannels[i][0]) continue;

        // Build embed payload for this channel (use channelId camelCase, embeds at top level)
        formatex(g_ktpDiscordPayloadBuf, charsmax(g_ktpDiscordPayloadBuf),
            "{^"channelId^":^"%s^",^"embeds^":[{^"title^":^"%s^",^"description^":^"%s^",^"color^":%d,^"footer^":{^"text^":^"%s - %s^"}}]}",
            g_ktpDiscordAuditChannels[i], escapedTitle, g_ktpDiscordEscapedBuf, color, escapedServer, mapName);

        ktp_discord_send_raw(g_ktpDiscordPayloadBuf);
        sent++;
    }

    return sent;
}

// ============================================================================
// RAW SENDING (INTERNAL)
// ============================================================================

/**
 * Send a raw JSON payload to the Discord relay
 * Used internally by other send functions
 *
 * @param payload   Complete JSON payload string
 */
stock ktp_discord_send_raw(const payload[])
{
    if (!g_ktpDiscordRelayUrl[0] || !g_ktpDiscordAuthSecret[0]) return;

    // Use AMXX curl module for proper HTTP requests
    ktp_discord_curl_post(g_ktpDiscordRelayUrl, payload);
}

/**
 * Send raw JSON to a specific endpoint (for edit operations)
 *
 * @param endpoint  Full URL endpoint
 * @param payload   Complete JSON payload string
 */
stock ktp_discord_send_raw_to(const endpoint[], const payload[])
{
    if (!g_ktpDiscordAuthSecret[0]) return;

    // Use AMXX curl module for proper HTTP requests
    ktp_discord_curl_post(endpoint, payload);
}

/**
 * Initialize persistent curl headers.
 * Called from ktp_discord_load_config() — which plugin_cfg re-fires EVERY
 * map change in extension mode, so this is per-map, not once-per-process.
 * The old list is deliberately LEAKED, never freed: a request posted just
 * before changelevel can still be in flight holding it when the next map's
 * config load runs (the v1.5.0 UAF class — freeing here handed libcurl a
 * dangling header list). Two small headers per map change is a bounded,
 * negligible leak; the nightly restart clears it.
 */
stock ktp_discord_init_headers()
{
    g_ktpDiscordCurlHeaders = curl_slist_append(SList_Empty, "Content-Type: application/json");
    formatex(g_ktpDiscordAuthHeader, charsmax(g_ktpDiscordAuthHeader), "X-Relay-Auth: %s", g_ktpDiscordAuthSecret);
    g_ktpDiscordCurlHeaders = curl_slist_append(g_ktpDiscordCurlHeaders, g_ktpDiscordAuthHeader);
}

/**
 * Internal: verify the relay's certificate against the module's CA bundle.
 * amxxcurl before 1.4.0-ktp has no usable bundle and fails this with code 77.
 */
stock ktp_discord_curl_tls(CURL:curl)
{
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2);
}

/**
 * Internal: start the transfer. On a non-zero return the completion callback
 * never fires, so the handle is freed here.
 *
 * @return  true if the transfer started
 */
stock bool:ktp_discord_curl_start(CURL:curl)
{
    new ret = curl_easy_perform(curl, "ktp_discord_curl_callback");
    if (ret != 0) {
        log_amx("[KTP Discord] curl perform did not start (%d)", ret);
        curl_easy_cleanup(curl);
        return false;
    }
    return true;
}

/**
 * Pre-warm the TLS connection to the Discord relay.
 * Fires a lightweight health check request so the DNS + TCP + TLS handshake
 * happens during plugin load (not during admin actions like .changemap).
 *
 * ONCE PER PROCESS, not per map. ktp_discord_load_config() is re-fired by
 * plugin_cfg on every map change in extension mode (see ktp_discord_init_headers
 * above), so this used to launch a fresh health GET per plugin per map. On
 * stall-prone hosts the map-load stall outruns the 3s timeout and each one logs
 * curl code 28 -- CHI:27015 logged 82 timeouts on a day with zero player
 * connects. The handshake it exists to avoid only needs doing once; the
 * connection is pooled after that.
 *
 * Do NOT "fix" the timeouts by raising the curl timeout -- that buries the
 * signal instead of removing the redundant work.
 */
stock ktp_discord_prewarm()
{
    if (!g_ktpDiscordEnabled || !g_ktpDiscordRelayUrl[0]) return;

    // Extension mode keeps globals across map changes, so this latch lives for
    // the whole process -- exactly the scope we want.
    if (g_ktpDiscordPrewarmed) return;
    g_ktpDiscordPrewarmed = true;

    // Build health check URL by replacing /reply with /health
    new healthUrl[256];
    copy(healthUrl, charsmax(healthUrl), g_ktpDiscordRelayUrl);
    new pos = containi(healthUrl, "/reply");
    if (pos != -1)
        copy(healthUrl[pos], charsmax(healthUrl) - pos, "/health");

    new CURL:curl = curl_easy_init();
    if (!curl) return;

    curl_easy_setopt(curl, CURLOPT_URL, healthUrl);
    ktp_discord_curl_tls(curl);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 3);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 2);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1);
    curl_easy_setopt(curl, CURLOPT_DNS_CACHE_TIMEOUT, 300);

    // GET request (no POST data)
    if (!ktp_discord_curl_start(curl))
        g_ktpDiscordPrewarmed = false;
}

/**
 * Internal: Perform a POST request using AMXX curl module
 *
 * @param url       URL to POST to
 * @param payload   JSON payload string
 */
stock ktp_discord_curl_post(const url[], const payload[])
{
    new CURL:curl = curl_easy_init();
    if (!curl) {
        log_amx("[KTP Discord] Failed to initialize curl");
        return;
    }

    // Set URL
    curl_easy_setopt(curl, CURLOPT_URL, url);

    ktp_discord_curl_tls(curl);

    // Use persistent headers (created once at config load, never freed per-request)
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, g_ktpDiscordCurlHeaders);

    // Set POST data (COPYPOSTFIELDS copies the data, safe even if payload buffer is reused)
    curl_easy_setopt(curl, CURLOPT_COPYPOSTFIELDS, payload);

    // Set timeout (5 seconds total, 2 seconds for connect)
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 2);

    // Enable TCP keepalive to maintain persistent connections
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1);

    // Cache DNS results for 5 minutes (avoids re-resolution blocking)
    curl_easy_setopt(curl, CURLOPT_DNS_CACHE_TIMEOUT, 300);

    // Perform request asynchronously
    ktp_discord_curl_start(curl);
}

/**
 * Callback for curl requests
 */
public ktp_discord_curl_callback(CURL:curl, CURLcode:code)
{
    if (code != CURLE_OK) {
        new error[128];
        curl_easy_strerror(code, error, charsmax(error));
        log_amx("[KTP Discord] curl error: %s (code %d)", error, code);
    }

    // Cleanup curl handle only — headers are persistent, never freed per-request
    curl_easy_cleanup(curl);
}

// ============================================================================
// UTILITY FUNCTIONS
// ============================================================================

/**
 * Get the configured relay URL
 *
 * @param output    Buffer to store URL
 * @param maxlen    Maximum buffer length
 */
stock ktp_discord_get_relay_url(output[], maxlen)
{
    copy(output, maxlen, g_ktpDiscordRelayUrl);
}

/**
 * Get the number of configured audit channels
 *
 * @return          Number of audit channels
 */
stock ktp_discord_get_audit_channel_count()
{
    return g_ktpDiscordAuditChannelCount;
}

/**
 * Get a specific audit channel ID by index
 *
 * @param index     Channel index (0-based)
 * @param output    Buffer to store channel ID
 * @param maxlen    Maximum buffer length
 * @return          true if channel exists at index, false otherwise
 */
stock bool:ktp_discord_get_audit_channel(index, output[], maxlen)
{
    if (index < 0 || index >= g_ktpDiscordAuditChannelCount) {
        output[0] = EOS;
        return false;
    }

    copy(output, maxlen, g_ktpDiscordAuditChannels[index]);
    return true;
}
