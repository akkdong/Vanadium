# Network Display

## 목적
Frame Buffer를 HDMI로 출력하는 Zynq 보드에서 VncClient 기능을 구현해 원격 디스플레이 역할을 한다.

## 기능
- VDMA(&VTC)를 통해 Frame Bufffer(Dual Frame)을 출력한다.
- Network Server를 통해 원격으로 부터 접속 정보를 받는다.
    - 장비에는 외부 입력 장치가 없기 때문에 사용자가 직접 제어할 수 없다.
    - 장비는 서버를 통해 원격 접속 정보를 수신하고 VncClient를 구동한다.
    - 중지 명령으로 구동 중인 VncClient를 중지할 수도 있다.
- 화면 구성
    - LVGL을 이용해서 화면을 구성한다.
    - 화면은 크게 접속 대기와 VNC로 나뉜다.
    - 접속 대기 상태에서는 화면에 장비 접속 정보(IP, 암호)를 표시한다.
    - VNC 동작 모두에서는 VNC의 Frame buffer를 표시한다.

## 소스 트리
    Vanadium 폴더에는 Zynq에서 구동되는 Baremetal 프로젝트가 위치한다.
    Vanadium_system, Vanadium_system_wrapper에는 BSP가 위치한다.

    Vanadium
      +-- inc       lv_conf.h
      +-- lvgl      lvgl source
      +-- src       app source
      +-- test      reference source

## Reference Source

### main-loop-example.cpp
- src 폴더의 VncClient 예제를 돌리기 위한 샘플 코드

### vdma-example.c
- HDMI 화면 출력을 위한 초기화 코드
- LVGL 연동 예제 코드

## App Source

src 폴더에는 baremetal 빌드를 위한 소스가 위치한다. 폴더에는 SDL & LVGL 환경에서 동작하던 VncClient에서 SDL, Socket 관련 부분을 걷어내고, lwip로 포팅(검증은 하지 않음)한 소스가 들어 있다. 

최종 목표는 Reference source와 이 소스를 기반으로 baremetal app을 만드는 것이다.

