# Vanadium Zynq-7000 Bare-Metal Application Technical Manual

## 1. 시스템 개요

`Vanadium`은 Xilinx Zynq-7000 (Cortex-A9, Standalone Bare-Metal) 보드에서 동작하는 네트워크 디스플레이 펌웨어입니다.  
AXI VDMA/VTC 기반 HDMI 720p 출력, LVGL 대기 화면 UI, lwIP Raw API 기반 TCP 제어 서버(Port 5999), 그리고 RFB 3.8 VNC 클라이언트를 단일 슈퍼루프(non-OS) 환경에 통합했습니다.

---

## 2. 하드웨어 및 BSP 요구 사항

### 2.1 하드웨어 주변장치
- **CPU**: ARM Cortex-A9 (`ps7_cortexa9_0`, VFPv3-hard, Little-Endian)
- **HDMI 출력 파이프라인**:
  - `XPAR_AXIVDMA_0_DEVICE_ID` (AXI VDMA MM2S Read 채널, 2 프레임 버퍼, 32-bit `XRGB8888`, 1280x720)
  - `XPAR_VTC_0_DEVICE_ID` (Video Timing Controller, Vivado 720p 프리셋)
  - `XPAR_GPIO_0_DEVICE_ID` (채널 2 출력 제어)
- **이더넷**: Zynq PS GEM0 (`XPAR_XEMACPS_0_BASEADDR`, Gigabit PHY)
- **타이머 / 인터럽트 / 엔트로피**:
  - `XScuGic` (GIC 인터럽트 컨트롤러: VDMA MM2S IRQ, SCU Timer IRQ, EmacPs IRQ)
  - `XScuTimer` (1ms 주기 인터럽트: `lv_tick_inc(1)` 및 lwIP 타이머 플래그 구동)
  - ARM Global Timer (`0xF8F00200`, CPU_CLK / 2, 64-bit): `xiltimer` `sleep()` 대체, `PerfStats` 정밀 계측, PIN 시드
  - Zynq XADC (`0xF8007100` / `XSysMon`): 부팅 시 센서 잡음 기반 6자리 PIN 엔트로피 수집

### 2.2 lwIP BSP 주요 설정 (`vanadium_system_wrapper`)
- `NO_SYS = 1`, `NO_SYS_NO_TIMERS = 1` (Raw API 폴링/타이머 직접 구동)
- `LWIP_DHCP = 1`, `DHCP_DOES_ARP_CHECK = 1`
- `TCP_WND = 65535` (64 KB TCP 수신 윈도우)
- `PBUF_POOL_SIZE = 1024`
- `XLWIP_CONFIG_N_RX_DESC = 512` (기가비트 버스트 수신 시 디스크립터 고갈 방지)

### 2.3 링커 스크립트 및 메모리 구성 (`src/lscript.ld`)
- DDR 영역: `ps7_ddr_0` (`0x00100000`, 길이 `0x0FF00000` ≈ 255 MB)
- `_HEAP_SIZE`: `0x4000000` (**64 MB**) — VNC 프레임버퍼(`3.68 MB`), `rbuf`(`3.68 MB`), `temp`(`3.68 MB`), zlib/miniz 스트림 4개, LVGL 동적 객체 수용
- `_STACK_SIZE`: `0x20000` (**128 KB**)
- `_IRQ_STACK_SIZE`: `0x4000` (**16 KB**)
- 정적 듀얼 VDMA 프레임버퍼(`DisplayDriver.cpp`): `s_frame0`, `s_frame1` 각 `1280 * 720 * 4 = 3,686,400 B` (64-byte 캐시라인 정렬)

---

## 3. 소스 트리 및 모듈 설명

```text
Vanadium/
├── inc/
│   └── lv_conf.h            # LVGL v9.5 설정 (32-bit XRGB8888, LV_USE_TJPGD=1, LV_USE_SYSMON=0)
├── lvgl/
│   └── src/libs/tjpgd/      # TJpgDec R0.03 (JD_FASTDECODE=2, HUFF_BIT=8, jd_decomp_xrgb8888)
├── src/
│   ├── AppConfig.h          # 해상도, MAC/Static IP, 제어 포트, 프로파일러 매크로
│   ├── main.cpp             # 초기화 시퀀스, 콜백 배선, 메인 슈퍼루프
│   ├── DisplayDriver.h/.cpp # GPIO/VTC/VDMA/GIC/SCU Timer, GlobalTimer sleep 패치, Direct-to-VDMA
│   ├── DisplayUI.h/.cpp     # LVGL Standby 화면 및 VNC 화면(Direct VDMA / LVGL 스케일 자동 분기)
│   ├── NetworkManager.h/.cpp# lwIP 초기화, DHCP/Static 폴백, 링크 복구, lwIP 타이머 구동
│   ├── PinGenerator.h/.cpp  # 부팅 시 6자리 접근 PIN 생성 (XADC + GlobalTimer + MAC)
│   ├── ControlServer.h/.cpp # lwIP Raw API TCP 텍스트 제어 서버 (Port 5999)
│   ├── VncClient.h/.cpp     # RFB 3.8 논블로킹 상태머신, FBU 파이프라이닝, Tight/ZRLE/Raw/CopyRect
│   ├── tight_decode.h/.c    # Tight 픽셀/팔레트/그래디언트 디코더
│   ├── zrle_decode.h/.c     # ZRLE 타일 디코더 (나눗셈 제거, 24-bit 인라인 패스트패스)
│   ├── zlib_inflate.h/.c    # miniz 기반 스트림 정렬 inflate 래퍼
│   ├── PerfStats.h/.cpp     # Global Timer 기반 2초 주기 UART 성능 프로파일러
│   ├── miniz/               # 임베디드 deflate/inflate 라이브러리
│   ├── encrypt/             # RFB VNC Authentication DES 구현
│   └── lscript.ld           # Zynq DDR 링커 스크립트
├── Debug/                   # Debug 빌드 출력 (`-O0 -g3`)
└── Release/                 # Release 빌드 출력 (`src/`, `miniz/`, `tjpgd/` `-O3`)
```

---

## 4. 초기화 시퀀스 및 메인 루프

```mermaid
flowchart TD
    S0["1. DisplayDriver::init()\n- GlobalTimer sleep() 패치\n- GPIO / VTC / VDMA / LVGL / GIC / 1ms SCU Timer"] --> S1
    S1["2. NetworkManager::init()\n- lwip_init() & xemac_add(GEM0)\n- PHY Autoneg & DHCP 시작"] --> S2
    S2["3. DisplayDriver::enableInterrupts()\n- ARM 전역 IRQ 활성화"] --> S3
    S3["4. PinGenerator::generate()\n- 6자리 동적 PIN 생성"] --> S4
    S4["5. DisplayUI::init() & ControlServer::start(:5999)\n- HDMI 대기 화면에 IP:5999 및 PIN 표시"] --> LOOP

    subgraph LOOP["Bare-Metal Super-Loop"]
        L1["NetworkManager::poll()\n- xemacif_input 최대 256패킷 드레인\n- tcp_fasttmr / tcp_slowtmr / etharp / dhcp / link_detect"]
        L2["VncClient::poll()\n- TX 버퍼 플러시 / 지연 FBU 요청 전송\n- TF_ACK_DELAY 즉시 ACK 플러시"]
        L3{"Direct VNC 활성?"}
        L4["DisplayDriver::pollDirectVncPresent()\n- 더티 사각형 복사 + D-Cache Flush + VDMA VSync Flip"]
        L5["lv_timer_handler()\n- Standby UI 또는 >720p VNC 스케일 렌더링"]
        L6["PerfStats::maybeReport()\n- 2초마다 UART 성능 지표 출력"]

        L1 --> L2 --> L3
        L3 -- Yes --> L4 --> L6 --> L1
        L3 -- No --> L5 --> L6
    end
```

### 4.1 `xiltimer` SCU Timer 충돌 우회 (`DisplayDriver.cpp`)
Vitis 2022.2 BSP의 `xiltimer_v1_1`은 다운카운터인 `XScuTimer`를 업카운터로 오판하여 `sleep()`이 즉시 리턴되고 1ms SCU 타이머 인터럽트와 충돌하는 문제가 있습니다. `DisplayDriver::init()` 최상단에서 `TimerInst.XTimer_ModifyInterval`을 64-bit ARM Global Timer (`0xF8F00200`) 기반 busy-wait 함수로 교체하여 lwIP PHY 자동 협상(`xemacpsif_physpeed.c`)과 1ms 타이머를 모두 정상화했습니다.

---

## 5. 디스플레이 파이프라인 (`DisplayDriver` & `DisplayUI`)

### 5.1 Direct-to-VDMA 고속 경로 (원격 해상도 `<= 1280x720`)
- VNC 연결 시 원격 해상도가 `1280x720` 이하이면 `DisplayUI`가 자동으로 `DisplayDriver::enterDirectVncMode()`를 활성화해 LVGL 소프트웨어 렌더링을 우회합니다.
- `VncClient`가 한 프레임(`FramebufferUpdate`) 디코딩을 완료하면 누적된 더티 바운딩 박스 `(dx, dy, dw, dh)`를 `submitDirectVncDirty()`로 전달합니다.
- `s_bufDirty[0]`과 `s_bufDirty[1]`에 각각 더티 영역을 누적하여 더블 버퍼 일관성을 유지하고, VDMA가 스왑 대기 중(`s_directSwapPending`)이 아닐 때 백버퍼에 해당 영역만 `memcpy`한 뒤 변경된 스캔라인 대역만 `Xil_DCacheFlushRange()`하고 `XAxiVdma_StartParking()`으로 다음 VSync에 티어링 없이 전환합니다.
- 720p 전체 화면 기준 복사 `~10 ms` + D-Cache 플러시 `~5.5 ms` = **총 `~16 ms/프레임`**.

### 5.2 LVGL 폴백 경로 (원격 해상도 `> 1280x720` 및 Standby)
- 대기 화면(IP, 포트, 6자리 PIN, 링크 상태, 상태 메시지)과 720p를 초과하는 원격 해상도는 LVGL이 처리합니다 (`LV_IMAGE_ALIGN_CONTAIN` 비율 유지 축소).

---

## 6. 원격 제어 서버 프로토콜 (`ControlServer`, TCP Port 5999)

- 최대 동시 접속: `APP_CTRL_MAX_CLIENTS = 4`
- 유휴 타임아웃: `APP_CTRL_IDLE_TIMEOUT_TICKS = 120` (~60초)
- 라인 단위 텍스트 프로토콜 (`\r\n` 또는 `\n` 종료, 명령어 대소문자 무시, 최대 `256 B`)
- 접속 직후 서버 배너 전송: `OK Vanadium Control Server ready (AUTH <pin> required)`

| 명령어 | 인증 필요 | 동작 | 응답 예시 |
|---|---|---|---|
| `PING` | 아니오 | 생존 확인 | `OK PONG` |
| `HELP` | 아니오 | 지원 명령 목록 | `OK Commands: AUTH, CONNECT, STOP, STATUS, PING, HELP, QUIT` |
| `AUTH <pin>` | 아니오 | 6자리 PIN 상수시간 검증 | `OK Authenticated` / `ERR Invalid PIN` |
| `CONNECT <host> [port] [pass]` | 예 | VNC 연결 시작 (기본 포트 5900) | `OK Connecting to 192.168.1.100:5900` |
| `STOP` / `DISCONNECT` | 예 | VNC 세션 종료 및 대기 화면 복귀 | `OK Stopped` |
| `STATUS` | 예 | 현재 상태/IP/대상/해상도 조회 | `OK STATE=VNC IP=192.168.1.50 TARGET=... RES=1280x720` |
| `FRAMEBUFFER` / `CAPTURE` / `SCREENSHOT` | 예 | 현재 HDMI 출력 중인 프런트 프레임버퍼 스냅샷(`XRGB8888`) 스트리밍 전송 | `OK FRAMEBUFFER 1280 720 XRGB8888 3686400\r\n` + 바이너리 3,686,400 B |
| `QUIT` / `EXIT` | 아니오 | 제어 세션 정상 종료 | `OK Bye` |

---

## 7. VNC 클라이언트 및 디코더 최적화 (`VncClient`)

### 7.1 지원 RFB 3.8 기능
- **보안 타입**: `1` (None), `2` (VNC Authentication — DES 챌린지 응답)
- **인코딩**: `7` (Tight + JPEG / Solid Fill / Palette / Gradient / Basic Zlib), `16` (ZRLE), `1` (CopyRect), `0` (Raw)
- **FBU 1-deep 파이프라이닝 (`VNC_ENABLE_FBU_PIPELINE = 1`)**: 현재 프레임의 `STATE_FBU_HEADER` 수신 시점에 다음 Incremental `FramebufferUpdateRequest`를 미리 전송해 서버 캡처/인코딩과 Zynq 디코딩을 병렬화합니다.
- **즉시 Delayed-ACK 플러시**: `VncClient::poll()`에서 `m_pcb->flags & TF_ACK_DELAY`를 감지하면 즉시 `tcp_ack_now()` + `tcp_output()`을 호출해 250ms `tcp_fasttmr` 대기 지연(Nagle+Delayed ACK 충돌)을 제거합니다.

### 7.2 고속 JPEG 디코더 (`lvgl/src/libs/tjpgd/`)
- `LV_USE_TJPGD = 1`, `JD_FASTDECODE = 2`, `HUFF_BIT = 8` (1.5 KB Huffman LUT로 Cortex-A9 L1 D-Cache 상주), `JD_SZBUF = 1024`
- `block_idct()`: AC 계수가 모두 0인 열에 대한 DC-only 버터플라이 생략
- `jd_decomp_xrgb8888()`: 중간 24-bit RGB 버퍼와 MCU당 콜백을 제거하고 `fb`에 32-bit `XRGB8888` 직접 출력
  - **4:2:0 (`16x16` MCU)**: 2x2 픽셀(4픽셀)당 Cb/Cr 색변환 1회 계산
  - **4:2:2 (`16x8` MCU)**: 2x1 픽셀(2픽셀)당 Cb/Cr 색변환 1회 계산
  - **클램핑**: `Clip8[v & 0x3FF]` 테이블 대신 `clamp_u8()` 사용 (ARMv7 1-사이클 `USAT` 명령어 생성 + `>511` 오버플로 반전 방지)

---

## 8. 주요 컴파일 타임 설정 매크로

| 파일 | 매크로 | 기본값 | 설명 |
|---|---|---|---|
| `src/AppConfig.h` | `APP_DISP_HOR_RES` / `VER_RES` | `1280` / `720` | HDMI 출력 해상도 |
| `src/AppConfig.h` | `APP_CTRL_SERVER_PORT` | `5999` | 원격 제어 TCP 포트 |
| `src/AppConfig.h` | `APP_STATIC_IP_0..3` | `192.168.1.10` | DHCP 타임아웃(12초) 시 폴백 IP |
| `src/AppConfig.h` | `APP_FIXED_ACCESS_PIN` | 주석 처리 | 정의 시 랜덤 PIN 대신 고정 PIN 사용 |
| `src/AppConfig.h` | `APP_ENABLE_PERF_STATS` | `1` | 2초 주기 UART 성능 프로파일러 출력 |
| `src/VncClient.cpp` | `VNC_ENCODING` | `USE_TIGHT_ENCODING` | `USE_TIGHT_ENCODING` / `USE_ZRLE_ENCODING` / `USE_RAW_ENCODING` |
| `src/VncClient.cpp` | `VNC_JPEG_QUALITY` | `7` | Tight JPEG 품질 레벨 (`0..9`) |
| `src/VncClient.cpp` | `VNC_COMPRESSION_LEVEL` | `6` | Tight 압축 레벨 (`0..9`, TightVNC JPEG 활성은 2 이상 필요) |
| `src/VncClient.cpp` | `VNC_ENABLE_FBU_PIPELINE` | `1` | 1-deep FBU 요청 파이프라이닝 |

---

## 9. 빌드 및 실행 방법

### 9.1 CLI 병렬 빌드 (Windows PowerShell, Vitis 2022.2)
```powershell
# Vitis 툴체인 경로 설정 (환경 변수 XILINX_VITIS 또는 실제 Vitis 설치 경로 사용)
$VitisDir = $env:XILINX_VITIS
$env:PATH = "$VitisDir\gnu\aarch32\nt\gcc-arm-none-eabi\bin;$VitisDir\gnuwin\bin;$VitisDir\bin;" + $env:PATH

# Vanadium 프로젝트 루트 디렉터리에서 Release 빌드 (권장, -O3 적용)
Push-Location ".\Release"
make -j8 main-build
Pop-Location

# Debug 빌드 (-O0 -g3)
Push-Location ".\Debug"
make -j8 main-build
Pop-Location
```
> **주의**: Vitis IDE에서 makefile을 재생성할 경우, Project Properties → C/C++ Build → Settings → ARM v7 g++ compiler → Optimization에서 Release 최적화 레벨을 `-O3`로 설정해두면 `src/`, `miniz/`, `tjpgd/`의 최대 성능이 유지됩니다.

### 9.2 UART 프로파일러 로그 해석
```text
[Perf 2046ms] VNC 1280x720: 12.5 fps (25 fbu, 25 rects[jpg=25 z=0 fill=0], 98% area, 950 KB/s, 1380 pkts) | HDMI: 12.5 fps | cpu=75% (rxbuf=12 inflate=0 px=1150 copy=260 dcache=130 ms) | fbu(wait=80 rx=1960 ms)
```
- `VNC / HDMI fps`: VNC 프레임 수신율 및 VDMA VSync 표시율
- `rects[jpg=J z=Z fill=F]`: JPEG / Zlib / Solid Fill 사각형 개수 분포
- `cpu=%`: 활성 CPU 점유율 (`rxbuf`: 수신 버퍼링/프레이밍, `inflate`: zlib 해제, `px`: JPEG/픽셀 디코딩, `copy`: VDMA 백버퍼 복사, `dcache`: D-Cache 플러시)
- `fbu(wait=W rx=R)`: `wait` = 이전 프레임 완료 후 다음 프레임 첫 바이트 도착까지의 유휴 대기 시간, `rx` = 프레임 헤더 수신부터 디코딩 완료까지의 소요 시간
