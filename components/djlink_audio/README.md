# djlink_audio

本番MP3は固定96ページのpcm_cache/supply/prefetch/cached_view/cached_engineを使用する。
Hot Cueも同じpoolへ非同期準備し、別PCM prefixや旧3窓queue/readerはない。
de-clickはscratch_envelope、Cue時刻換算/repeat mailboxはhotcueへ分離する。
現契約はPCMチャンク計画。以下は既存P4/PICOLA部品の経緯。

ESP-IDF非依存のP4再生timeline。Deck snapshotのQ32.32 beat位置をoutput frame上で進め、
loop音源のsource frame Q32.32へ変換する。

`djlink_audio_wav`はRIFF/WAVE PCM 48 kHz/16-bit/stereoを境界検証して開く。
未知chunkはpadding込みでskipし、複数fmt/data、切詰め、不一致formatを拒否する。

- sample clock補正入力は±500 ppmに制限する。初期値は0で、未計測の補正を推測して適用しない。
- `synchronized=false`は診断値であり、確定済み再生を停止しない。
- local時刻からoutput frameへの変換は境界を早く適用しないようceilする。
- block内transition offsetを返し、active/staged切替をsample境界で分割できる。
- 初期補間は線形補間。time-stretchは行わず、Tempo変更でpitchも変化する。
- P4の1拍loopだけを受理し、`frames_per_beat == track_frames`とnative tempo/sample rateの整合を検証する。
- 同一session/generationのrevision逆行と、将来revisionのoutput frame逆行を拒否する。

`djlink_audio_wav_parse_stream`はfile先頭prefixとfile長からstream用のdata位置を求める。
48 kHz/stereoのPCMとWAVE_FORMAT_EXTENSIBLE(PCM)の16/24-bitを受理し、fmt/dataはprefix内、
chunkはRIFF長・file長以内を要求する。`djlink_audio_pcm_to_s16`は24-bitを上位16 bitへ切捨てる
（ditherなし）。前方走査のためin-place変換できる。

`djlink_audio_picola_cycle`は48 kHz/16-bit monoのPICOLAホスト参照実装。
AMDFで周期を探索し、2周期→1周期のcrossfade（高速化）または1周期挿入（低速化）の後に
無加工区間を置く。rateはsource/output比のpermille（840〜1160）、1000は完全copy。
探索範囲は96〜960 samples内で指定し、P5計画の3 presetを呼出側で選ぶ。
整数sampleへの丸めにより1 cycleの比率誤差はoutput長0.5 sample相当以下。
入力・出力は重複不可。入力不足・出力不足はfalseで、出力とresultを変更しない。
周期探索に2×max_lag、cycle本体にresult.consumed相当の入力が必要となる。
unityに近いrateでは無加工区間が長く、最大約96万sampleのbufferを要求し得るため、
これはホストで方式を検証するためのAPIである。firmware CMakeには含めていない。
cycle参照実装の実音楽レンダリングはP5計画の条件でユーザー聴感受入済み。
mono変換・L/R複製とHP1/PIE経路は後述のとおり実装。timeline接続・実機CPU負荷は未検証。

`djlink_audio_picola_stream`は上記と同じ周期探索・crossfadeを使う有界ホストstream実装。
入力窓と未出力spliceは各1,920 mono samples、PCM 7,680 bytes。ホスト64-bit gccでは
管理領域込み7,760 bytes（探索callback追加後）。小さいaudio task stackではなくownerの外部領域へ確保する。
動的確保・SDK依存なし。単一ownerがinit→process→finish→空入力process(doneまで)を呼ぶ。
processは実際のconsumed/producedを返すため、未消費入力は次回も渡す。
出力容量0では入力も消費しない。入出力bufferとstateのaliasは禁止。
無加工区間は残数のみを保持し、cycle長の丸め端数を累積する。
EOFは短い探索窓を等速で出し、進行中copyは実在入力だけで終える。追加の無音・末尾破棄なし。
最終frame比は近似であり、ホスト試験では理想長との差を2×max_lag+1 samples以内で確認する。
rate変更は未出力spliceを排出後に適用し、長いcopy残数を取り消す（最大1,920 samples持越し）。
同じrateの再指定は端数を保持し、新rateへの変更時だけ再初期化する。presetはinit時に固定。
finish後の入力追加とrate変更は拒否する。resetはrequested rateとpresetを保ち、
未処理入力・未出力splice・端数・EOFを破棄するのでseek/session変更で使える。
両bufferをどう分割しても同じ入力・同じ出力sample位置のrate操作なら出力が一致する。
`set_search`は空状態で周期探索backendを設定でき、reset後も保持する。既定はscalar。
firmware CMakeとNAND stream再生経路へ接続済み。実機の測定結果はまだない。
stream版の端数累積・EOF処理はcycle参照版と異なるため、聴感受入を自動継承しない。

`djlink_audio_picola_search_wide`はPIE向けの16→32-bit拡張・mod 4別探索をSDK非依存に実装する。
探索workspaceは11,552 bytes（16-byte整列）。4 laneのSAD primitiveを差し替え、
hostのscalarモデルとtargetのPIE assemblyで同じ探索を行う。最大full-scale差65535を保持し、
1 laneの和は最大240×65535なので32-bit飽和に達しない。同点は最小lag。
PIEの実命令・core・SRAM範囲の検査と起動self-testはMosaico output adapter側が持つ。
`djlink_audio_stereo_to_mono`はL/R平均を0方向へ整数丸めし、前方in-place変換できる。
`djlink_audio_mono_to_stereo`は非重複bufferへ同値L/Rを展開する。
