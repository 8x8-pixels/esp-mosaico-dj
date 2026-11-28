# djlink_common

SDK非依存のv3 HELLO/SESSIONとTIME_REQ/RESPの手動LE codec、観測検証・raw RTT/offset演算を実装。
P1 v2とはversion/capabilitiesが異なり混在を拒否する。Beat codecはdjlink_syncに配置する。
wire形式は protocol で先に定義する。
