# Vanadium Network Display — 프로젝트 진행 내역 및 최적화 정리

## 1. 프로젝트 개요 및 목표 달성 현황

[TODO.md](TODO.md)에 정의된 Zynq-7000 Bare-Metal 기반 원격 HDMI 디스플레이 구현 목표를 모두 완료하고, 실사용 수준의 실시간 스트리밍 성능 확보를 위해 VNC 수신 파이프라인 최적화 및 Windows DXGI 전용 에이전트 서버까지 확장 구현했습니다.

| 구분 | 목표 항목 | 상태 | 비고 |
|---|---|---|---|
| 디스플레이 | AXI VDMA + VTC 기반 1280x720 32-bit Dual Framebuffer 출력 | 완료 | LVGL UI + Direct-to-VDMA 고속 경로 이중화 |
| UI | LVGL 기반 대기 화면(IP/포트/PIN) 및 VNC 화면 전환 | 완료 | 720p 이하 Direct VDMA, 720p 초과 LVGL 비율 맞춤 |
| 원격 제어 | 외부 입력 없는 장비를 위한 TCP 텍스트 제어 서버 (Port 5999) | 완료 | 부팅 시 XADC/GlobalTimer 기반 6자리 동적 PIN 생성 |
| 네트워크 | Zynq GEM0 + lwIP Raw API (DHCP + Static IP 자동 폴백) | 완료 | 케이블 재연결 시 DHCP 자동 재시작 |
| VNC 클라이언트 | Bare-Metal lwIP Raw API 기반 RFB 3.8 `VncClient` | 완료 | Tight+JPEG(`tjpgd`), ZRLE, CopyRect, Raw 지원 |
| 제어/송신 에이전트 | Windows Winsock2 제어 클라이언트 + DXGI VNC 서버 내장 | 완료 | 원커맨드 `stream`, `monitors`, `--crop` 영역 선택 지원 |
| 코딩 규칙 | 전체 소스 코드 주석 영문 작성 | 완료 | `Vanadium/src/`, `Vanadium/agent/` 비-ASCII 주석 0건 검증 |

---

## 2. 전체 시스템 아키텍처

```mermaid
flowchart LR
    subgraph PC["Windows PC (vanadium-agent.exe)"]
        DXGI["DxgiCapturer\n(D3D11 + DXGI 1.2\nGPU Crop / Cursor)"]
        WIC["JpegEncoder\n(WIC 24bppBGR\nBaseline SOF0 JPEG)"]
        VSRV["FastVncServer\n(RFB 3.8, TCP_NODELAY\nAtomic 1-Rect Tight JPEG)"]
        CCLI["ControlClient\n(Winsock2 TCP)"]
        DXGI --> WIC --> VSRV
    end

    subgraph ZYNQ["Zynq-7000 Bare-Metal (Vanadium.elf)"]
        NET["NetworkManager\n(GEM0 + lwIP Raw API)"]
        CSRV["ControlServer\n(TCP :5999, PIN Auth)"]
        VCLI["VncClient\n(RFB 3.8 + Pipeline\n+ Fast Delayed-ACK Flush)"]
        DEC["TJpgDec (JD_FASTDECODE=2)\njd_decomp_xrgb8888\n(4:2:0 / 4:2:2 + ARM USAT)"]
        DISP["DisplayDriver\n(Direct-to-VDMA Dirty Rect\nDual FB + VSync Parking)"]
        UI["DisplayUI\n(LVGL Standby Screen)"]
        HDMI["HDMI Out\n1280x720 @ 60Hz"]

        NET --> CSRV
        NET --> VCLI --> DEC --> DISP --> HDMI
        CSRV --> UI --> DISP
    end

    CCLI -- "TCP :5999 (AUTH / CONNECT / STOP)" --> CSRV
    VSRV -- "TCP :5900 (RFB 3.8 Tight JPEG / Raw)" --> VCLI
```

---

## 3. 주요 트러블슈팅 및 해결 기록

| # | 증상 | 근본 원인 | 해결 방법 |
|---|---|---|---|
| 1 | `xtime_l.h: No such file or directory` 컴파일 오류 | BSP가 `xiltimer_v1_1` (`XPAR_XILTIMER_ENABLED`)을 사용해 레거시 `xtime_l.h` 미포함 | `PinGenerator`가 Zynq 64-bit ARM Global Timer (`0xF8F00200`) 레지스터를 직접 읽도록 변경 |
| 2 | 부팅 시 `[Display] GIC/Timer initialization failed` | `XAxiVdma_SetFrameCounter()`가 S2MM 비활성 상태에서도 `WriteFrameCount == 0`을 거부 (`xaxivdma.c:1131`) | `DisplayDriver::initVdma()`에서 `frameCfg.WriteFrameCount = 1` 설정 |
| 3 | 부팅 시 `Auto negotiation error` / `Phy setup failure init_emacps` | Vitis 2022.2 `xiltimer_v1_1/src/scutimer.c`가 다운카운터인 `XScuTimer`를 업카운터로 처리하여 `sleep(1)`이 ~50 ns 만에 즉시 리턴 + 1ms SCU 타이머와 충돌 | `DisplayDriver::init()`에서 `TimerInst.XTimer_ModifyInterval`을 64-bit ARM Global Timer busy-wait 핸들러로 리다이렉트 |
| 4 | Windows 루프백 테스트 `WSAEACCES (10013)` 및 한글 오류 깨짐 | 테스트 포트(15999)가 Windows 제외 포트 범위에 포함, `FormatMessageA` 기본 로캘 CP949 출력 | 에페메랄 포트(`0`) 사용 및 `MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US)` 지정 |
| 5 | TightVNC 연동 시 대형 갱신 `0.5~1.0 fps` 정체 | TightVNC 기본 `PollingInterval = 1000 ms` + LVGL `DIRECT` 모드의 풀프레임 이중 복사 + `PERF_MONITOR`/`MEM_MONITOR`의 300ms 주기 강제 리드로우 | Direct-to-VDMA 더티 사각형 전송 도입, `LV_USE_SYSMON 0` 비활성화, TightVNC 폴링 주기 단축 |
| 6 | Tight 인코딩 전환 시 JPEG 미사용 및 `507 rects/f`, `inflate=845 ms` | `VNC_COMPRESSION_LEVEL = 1` 전송 시 TightVNC `m_conf[1]`의 `maxRectSize = 2048` 제한으로 JPEG 최소 면적 기준 미달 | `VNC_COMPRESSION_LEVEL = 6`으로 복원해 TightVNC JPEG 발동 확인 (트래픽 8배 감소, `inflate` 55배 감소) |
| 7 | 프레임 간 `fbu(wait)`가 `~125 ms`로 고정 | lwIP `TF_ACK_DELAY`가 250ms `tcp_fasttmr()` 주기로만 전송되어 서버 TCP Nagle과 충돌 (평균 125ms 지연) | `VncClient::poll()`에서 이더넷 RX 버스트 직후 `TF_ACK_DELAY` 즉시 플러시 (`tcp_ack_now` + `tcp_output`) |
| 8 | TightVNC 2.8.8x `Use D3D driver` 활성화 시 초기 접속 7초 스톨 및 동영상 타일 모자이크 | TightVNC D3D 초기화 지연 + 비동기 다중 타일 분할 폴링 구조의 한계 | `vanadium-agent.exe`에 자체 **D3D11/DXGI 1.2 + WIC JPEG RFB 서버** 내장 (원자적 1-사각형 프레임 전송) |
| 9 | 자체 WIC JPEG 인코더 초기 실행 시 세로줄 패턴 및 R/B 색상 반전 | `IWICBitmapFrameEncode::SetPixelFormat()`이 `32bppBGR` 요청을 `24bppBGR`로 변경해 반환했는데 4바이트 BGRA를 그대로 전달 | `GUID_WICPixelFormat24bppBGR` 협상 확인 후 3바이트(4바이트 정렬 스트라이드) 패킹 적용 |

---

## 4. 성능 최적화 단계별 측정 결과 (1280x720 풀스크린 동영상 기준)

| 단계 | 주요 변경 사항 | VNC/HDMI FPS | Zynq CPU / 프레임 | 서버 대기 (`fbu wait`) | 전송량 / 프레임 |
|---|---|---|---|---|---|
| Baseline | LVGL 풀프레임 렌더링 + TightVNC ZRLE (`Poll=1000ms`) | 1.0 fps (부분 13~14 fps) | ~500 ms (LVGL 지배) | ~1,000 ms | ~300~500 KB |
| 1단계 | Direct-to-VDMA 더티 사각형 + `LV_USE_SYSMON 0` | 1.0 fps (소영역 **42/31 fps**) | `copy+dcache` = **16 ms** | ~1,000 ms | ~300~400 KB |
| 2단계 | TightVNC `Poll=30ms` + ZRLE/Tight 디코더 고속화 + FBU 파이프라이닝 + `-O3` | 2.9~3.4 fps | 128 ms (`inflate=83, px=25`) | ~150~175 ms | ~900 KB |
| 3단계 | Tight + JPEG (`TJpgDec` `JD_FASTDECODE=2`, `-O3`, `COMPR_LEVEL=6`) | 3.7~3.9 fps | 113 ms (`inflate=2, px=89`) | ~151 ms | ~110 KB |
| 4단계 | `jd_decomp_xrgb8888()` (4:2:0/4:2:2 직접 출력 + `HUFF_BIT=8` + DC-only IDCT + `USAT`) + Delayed-ACK 플러시 | 4.8~5.8 fps | **~67 ms** (`px=50, disp=16`) | ~110~130 ms | ~100~120 KB |
| 5단계 | `vanadium-agent` 내장 DXGI Desktop Duplication + WIC `24bppBGR` JPEG (원자적 1-Rect) | **7.9+ fps** *(24bpp 수정 후 추가 상승)* | PC 총 **4.5 ms** (`cap=1.8, enc=2.7, send=0.1`) | **< 5 ms** | 정상 색 복구 후 대폭 감소 |

---

## 5. 문서 목록

- [TODO.md](TODO.md): 초기 프로젝트 요구사항 및 구조 명세
- [DEVELOPMENT_SUMMARY.md](DEVELOPMENT_SUMMARY.md): 프로젝트 진행 내역, 트러블슈팅, 성능 최적화 결과 (본 문서)
- [ZYNQ_BAREMETAL_MANUAL.md](ZYNQ_BAREMETAL_MANUAL.md): Zynq-7000 Bare-Metal 애플리케이션 기술 매뉴얼
- [AGENT_TECHNICAL_MANUAL.md](AGENT_TECHNICAL_MANUAL.md): Windows 제어 에이전트 및 DXGI VNC 서버 기술 매뉴얼
