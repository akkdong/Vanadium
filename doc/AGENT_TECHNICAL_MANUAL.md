# Vanadium Windows Control Agent & DXGI VNC Server Technical Manual

## 1. 개요

`vanadium-agent.exe` (`Vanadium/agent/`)는 Windows PC에서 Zynq-7000 Vanadium 보드를 원격 제어하고, 별도의 외부 VNC 서버(TightVNC 등) 없이 **Direct3D 11 / DXGI Desktop Duplication + Windows WIC JPEG** 기반으로 고성능 화면 스트리밍까지 수행하는 단일 실행 파일입니다.

외부 서드파티 라이브러리 의존성 없이 Windows SDK 내장 API (`ws2_32`, `d3d11`, `dxgi`, `windowscodecs`, `ole32`, `user32`, `gdi32`)만으로 CMake + MSVC 환경에서 빌드됩니다.

---

## 2. 아키텍처 및 소스 구성

```text
Vanadium/agent/
├── CMakeLists.txt       # C++17 MSVC/Windows SDK 빌드 정의
├── main.cpp             # CLI 파서, monitors/stream/serve/connect/stop/status/ping/shell 진입점
├── ControlClient.h/.cpp # Winsock2 TCP 제어 클라이언트 (Port 5999, 로컬 LAN IP 자동 감지)
├── DxgiCapturer.h/.cpp  # D3D11 + DXGI 1.2 Desktop Duplication, GPU 크롭, 커서 합성, 다운스케일, GDI 폴백
├── JpegEncoder.h/.cpp   # Windows WIC 인메모리 Baseline JPEG 인코더 (24bppBGR, 4:2:0 / 4:2:2)
├── ImageWriter.h/.cpp   # 수신 프레임버퍼(XRGB8888) 파일 저장기 (.png, .bmp, .jpg, .raw)
├── FastVncServer.h/.cpp # 초저지연 RFB 3.8 서버 (원자적 1-사각형 Tight JPEG 및 무손실 Raw)
└── README.md            # 빠른 사용 가이드
```

### 2.1 `stream` 모드 동작 시퀀스

```mermaid
sequenceDiagram
    participant User as User (PowerShell)
    participant Agent as vanadium-agent.exe
    participant BoardCtrl as Zynq ControlServer (:5999)
    participant BoardVnc as Zynq VncClient

    User->>Agent: vanadium-agent <board_ip> --pin <PIN> stream [--monitor N --crop ...]
    Agent->>BoardCtrl: TCP Connect + AUTH <PIN>
    BoardCtrl-->>Agent: OK Authenticated
    Note over Agent: getsockname()으로 보드와 통신하는 PC LAN IP 자동 감지
    Note over Agent: FastVncServer 시작 (DXGI 캡처 + WIC JPEG + TCP :5900 리슨)
    Agent->>BoardCtrl: CONNECT <local_ip> 5900
    BoardCtrl-->>Agent: OK Connecting...
    Agent->>BoardCtrl: QUIT (유휴 타임아웃 방지)
    BoardVnc->>Agent: RFB 3.8 Handshake + SetEncodings (Tight JPEG)
    loop Real-Time Streaming (Pipelined)
        BoardVnc->>Agent: FramebufferUpdateRequest
        Note over Agent: DXGI GPU 캡처(~1.8ms) + WIC 24bppBGR JPEG(~2.7ms)
        Agent->>BoardVnc: FramebufferUpdate (1 Atomic Tight JPEG Rect, TCP_NODELAY)
    end
    User->>Agent: Ctrl+C
    Agent->>BoardCtrl: 새 TCP 세션 -> AUTH <PIN> -> STOP -> QUIT
    BoardCtrl-->>Agent: OK Stopped (HDMI 대기 화면 복귀)
```

---

## 3. 모듈별 상세 기술 사양

### 3.1 `DxgiCapturer` (화면 캡처 엔진)
- **DPI 인식**: `main()` 시작 시 `SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)`를 호출하여 고해상도/배율 적용 모니터에서도 항상 물리 픽셀 좌표로 동작합니다.
- **멀티 모니터 / 멀티 GPU 지원**: `IDXGIFactory1::EnumAdapters1` → `EnumOutputs`로 모든 GPU 어댑터의 출력을 열거하고, 선택된 모니터(`--monitor N`)가 연결된 해당 GPU 어댑터에 직접 `D3D11CreateDevice()`를 생성합니다(예: Intel Iris Xe와 NVIDIA GTX 동시 장착 시스템에서 모든 모니터 캡처 가능).
- **GPU 레벨 크롭 (`--crop`)**:
  - 크롭이 지정되면 스테이징 텍스처를 전체 모니터 크기가 아닌 **크롭 크기(`m_srcW x m_srcH`)**로 생성하고, `ID3D11DeviceContext::CopySubresourceRegion()`으로 해당 영역만 GPU → CPU 복사합니다.
  - DXGI 더티 사각형(`GetFrameDirtyRects` / `GetFrameMoveRects`)을 크롭 영역과 교집합 계산하므로 **크롭 영역 바깥의 화면 변화는 무시**합니다.
  - 크롭 크기가 `--max-size`(기본 `1280x720`) 이하이면 스케일링 없이 **1:1 네이티브 픽셀**을 유지합니다.
- **비율 유지 다운스케일**: 캡처 영역이 `--max-size`보다 크면 16.16 고정소수점 바이리니어 보간으로 `maxW x maxH` 이내의 짝수 해상도(4:2:0 JPEG 호환)로 축소합니다.
- **마우스 커서 합성**: DXGI `GetFramePointerShape`의 `MONOCHROME`, `COLOR` (알파 블렌딩), `MASKED_COLOR` 3종 커서를 지원하며 크롭 오프셋을 자동 반영합니다.
- **자동 복구 및 폴백**: UAC/해상도 전환 등으로 `DXGI_ERROR_ACCESS_LOST` 발생 시 Duplication을 자동 재초기화하며, DXGI 초기화 자체가 불가능한 환경에서는 GDI `BitBlt` 폴백으로 전환합니다.

### 3.2 `JpegEncoder` (Windows WIC 인메모리 인코더)
- `VectorOutputStream`: `std::vector<uint8_t>`에 직접 기록하는 경량 COM `IStream` 구현으로 프레임당 `HGLOBAL` 할당/복사를 제거했습니다.
- **픽셀 포맷 협상**: `GUID_WICPixelFormat24bppBGR`을 요청하고 반환된 포맷(`24bppBGR` / `24bppRGB`)을 확인해 4바이트 정렬 스트라이드로 3바이트 패킹합니다.
- **출력 규격**: 표준 Baseline DCT (`SOF0`), 8-bit, 표준 Huffman 테이블(`0x00`/`0x11`), YCbCr `4:2:0`(기본, `TJpgDec` 최고 속도) 또는 `4:2:2`(`--422` 옵션)로 인코딩하여 Zynq `tjpgd`와 100% 호환됩니다.

### 3.3 `FastVncServer` (RFB 3.8 서버)
- **소켓 튜닝**: `TCP_NODELAY = TRUE`, `SO_SNDBUF = 256 KB`, `SO_RCVTIMEO / SO_SNDTIMEO = 5000 ms`
- **단일 원자적 프레임 전송**: 전체 `FramebufferUpdate`(헤더 + 사각형 헤더 + Tight 제어 바이트 `0x90` + compact length + JPEG 바이트)를 단일 버퍼(`m_sendBuf`)에 조립해 일괄 전송합니다.
- **인코딩 선택**:
  - 기본: 클라이언트가 Tight(`7`)와 JPEG 품질(`-32..-23`)을 지원하면 Tight JPEG 전송 (`--quality`로 품질 강제 가능, `0` 지정 시 클라이언트 요청 품질 추종)
  - `--raw` 또는 Tight 미지원 클라이언트: 무손실 Raw(`0`) 전송 (32-bit LE XRGB8888 또는 클라이언트 `SetPixelFormat` 16-bit RGB565 지원)
- **2초 주기 서버 성능 로그**:
  ```text
  [Server 2027ms] 14.5 fps (29 frames, 100% area, 78.4 KB/f, 1120 KB/s) | avg ms: cap=1.8 enc=2.6 send=0.1
  ```

---

## 4. 빌드 방법 (Windows)

**필수 도구**: CMake 3.16+, Visual Studio (MSVC C++17, Windows 10/11 SDK)

```powershell
# Vanadium 프로젝트 루트 디렉터리에서 실행
Set-Location ".\agent"
cmake -S . -B build
cmake --build build --config Release
```

생성된 실행 파일: `build\Release\vanadium-agent.exe`

---

## 5. CLI 명령어 레퍼런스

### 5.1 전역 사용법
```text
vanadium-agent.exe monitors
vanadium-agent.exe serve [stream-options]
vanadium-agent.exe <board_ip> [control-options] [command [args...]]
```

### 5.2 Control 옵션
| 옵션 | 기본값 | 설명 |
|---|---|---|
| `-p`, `--port <port>` | `5999` | 보드 `ControlServer` TCP 포트 |
| `--pin <pin>` | 없음 | 보드 HDMI 대기 화면에 표시된 6자리 PIN |
| `-t`, `--timeout <ms>` | `5000` | 제어 소켓 연결/입출력 타임아웃 (ms) |
| `-h`, `--help` | - | 도움말 출력 |

### 5.3 주요 명령어
| 명령어 | 설명 |
|---|---|
| `monitors` | 연결된 모든 모니터 인덱스, 해상도, 위치, GPU 이름 출력 |
| `stream [stream-options]` | 내장 DXGI VNC 서버 기동 + 보드 자동 연결 + `Ctrl+C` 시 보드 `STOP` |
| `serve [stream-options]` | 보드 제어 없이 단독 DXGI VNC 서버 실행 |
| `connect <host> [port] [pass]` | 보드를 외부 VNC 서버(TightVNC/UltraVNC 등)에 연결 |
| `stop` | 보드의 현재 VNC 표시 중지 및 대기 화면 복귀 |
| `status` | 보드 상태(`STATE`, `IP`, `TARGET`, `RES`) 조회 |
| `capture [output_file]` | 보드의 현재 HDMI 프레임버퍼를 다운로드해 파일로 저장 (`.png` 기본, `.bmp`, `.jpg`, `.raw`; 별칭: `screenshot`, `framebuffer`, `fb`, 파일명 생략 시 `vanadium_fb_YYYYMMDD_HHMMSS.png` 자동 생성; `shell` 모드에서도 지원) |
| `ping` | PIN 없이 보드 제어 서버 응답 확인 (`OK PONG`) |
| `shell` (또는 명령 생략) | 대화형 제어 셸 진입 |

### 5.4 Stream / Serve 옵션
| 옵션 | 기본값 | 설명 |
|---|---|---|
| `--vnc-port <port>` | `5900` | 로컬 DXGI VNC 서버 리슨 포트 (`0` 지정 시 OS 자동 할당) |
| `--bind-ip <ip>` | 자동 감지 | 보드에 전달할 PC IP 수동 지정 |
| `--monitor <idx>` | `0` | 캡처할 모니터 인덱스 (`monitors` 명령으로 확인) |
| `--crop <spec>` | 전체 | 큰 모니터에서 원하는 부분 영역만 1:1 캡처:<br>- `center`: 중앙 `1280x720` (또는 `--max-size`)<br>- `X:Y`: `(X, Y)` 시작 `1280x720` 영역<br>- `X:Y:W:H`: `(X, Y)` 시작 `WxH` 영역<br>*(PowerShell에서는 `:` 구분자 사용 시 따옴표 불필요, `,`는 따옴표로 감싸서 사용 가능)* |
| `--quality <0..100>` | `78` | WIC JPEG 화질 (권장 `65~85`, `0`은 클라이언트 요청값 따름) |
| `--422` | 꺼짐 (`4:2:0`) | YCbCr `4:2:2` 서브샘플링 사용 (컬러 텍스트/UI 선명도 향상) |
| `--raw` | 꺼짐 | 무손실 Raw 모드 (JPEG 압축 없음) |
| `--test-pattern` | 꺼짐 | 합성 애니메이션 그라데이션 패턴 송신 (순수 전송/디코드 벤치마크용) |
| `--fps <0..240>` | `60` | 최대 캡처 FPS 상한 (`0` = 무제한) |
| `--max-size <WxH>` | `1280x720` | 출력 최대 해상도 (`0x0` 지정 시 스케일링 비활성화) |

---

## 6. 실전 사용 예시 (PowerShell)

```powershell
# 1. 모니터 목록 및 해상도/좌표 확인
.\vanadium-agent.exe monitors

# 2. 0번 모니터(2560x1600) 중앙 1280x720 영역을 1:1 네이티브 스트리밍
.\vanadium-agent.exe 192.168.1.50 --pin 482917 stream --monitor 0 --crop center

# 3. 0번 모니터의 (640, 440) 위치에서 1280x720 영역 선택 + 화질 72 (고속 동영상용)
.\vanadium-agent.exe 192.168.1.50 --pin 482917 stream --monitor 0 --crop 640:440 --quality 72

# 4. 1번 모니터(1920x1080) 전체를 1280x720으로 축소해 선명한 텍스트(4:2:2)로 스트리밍
.\vanadium-agent.exe 192.168.1.50 --pin 482917 stream --monitor 1 --quality 82 --422

# 5. 3번 모니터(1280x720) 전체를 무손실 Raw로 스트리밍
.\vanadium-agent.exe 192.168.1.50 --pin 482917 stream --monitor 3 --raw

# 6. 기존 VNC 서버가 5900 포트를 사용 중일 때 5901 포트 사용
.\vanadium-agent.exe 192.168.1.50 --pin 482917 stream --vnc-port 5901

# 7. 보드의 현재 HDMI 프레임버퍼 캡처 및 파일 저장 (.png / .bmp / .jpg / .raw)
.\vanadium-agent.exe 192.168.1.50 --pin 482917 capture screen.png
.\vanadium-agent.exe 192.168.1.50 --pin 482917 capture screen.bmp
.\vanadium-agent.exe 192.168.1.50 --pin 482917 capture dump.raw

# 8. 보드 상태 확인 / 수동 종료
.\vanadium-agent.exe 192.168.1.50 --pin 482917 status
.\vanadium-agent.exe 192.168.1.50 --pin 482917 stop
```

---

## 7. 문제 해결 (Troubleshooting)

1. **`bind(port 5900) failed: WSA 10048`**: 다른 VNC 서버(TightVNC 등)가 5900 포트를 점유 중입니다. 기존 VNC 서버를 종료하거나 `--vnc-port 5901` 옵션을 사용하세요.
2. **보드가 PC에 접속하지 못함 (연결 타임아웃)**: Windows Defender 방화벽에서 `vanadium-agent.exe`의 개인 네트워크 인바운드 허용이 필요하거나, 다중 NIC 환경에서 잘못된 IP가 선택된 경우 `--bind-ip <보드와 같은 대역의 PC IP>`를 명시하세요.
3. **`DXGI unavailable (HRESULT 0x80070005 / 0x887A0004)`**: 원격 세션(RDP)이나 비대화형 서비스 콘솔에서는 DXGI Desktop Duplication이 차단됩니다. 로컬 로그인 데스크톱 터미널에서 실행하세요. 노트북 하이브리드 GPU에서 실패 시 Windows *그래픽 설정*에서 `vanadium-agent.exe`의 GPU 선호도를 조정하면 해결됩니다.
4. **동영상 FPS를 더 높이고 싶을 때**: `--quality 65` (또는 `60`)와 기본 `4:2:0` 모드를 사용하고, 720p를 초과하는 모니터에서는 전체 축소 대신 `--crop`으로 1280x720 영역을 지정하면 최대 FPS가 나옵니다.
