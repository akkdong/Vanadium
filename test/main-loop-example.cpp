static void onVncEvent(VncClient* client, VncClient::EventType_e ev, VncClient::Error_e err, void* user)
{
    if (ev == VncClient::EVENT_CLIENT_STARTED) {
        // client->getWidth(), client->getHeight()로 LVGL 캔버스 초기화
    } else if (ev == VncClient::EVENT_CLIENT_FAILED || ev == VncClient::EVENT_CLIENT_FINISHED) {
        // 연결 종료/오류 처리
    }
}

static void onVncFrame(VncClient* client, const uint32_t* fb, uint16_t w, uint16_t h, void* user)
{
    // fb (w * h * 4 bytes, ARGB8888/XRGB8888)를 LVGL 캔버스 또는 LCD 버퍼에 반영
}

// 초기화
VncClient::Callbacks cb = { onVncEvent, onVncFrame, NULL };
VncClient vnc(&cb);
vnc.connectToServer("192.168.1.10", 5900, "password");

// Bare-metal 메인 루프
while (1) {
    ethernetif_input(&gnetif); // 수신 패킷 -> lwIP tcp_recv -> VncClient 상태 머신
    sys_check_timeouts();      // lwIP 타이머 -> tcp_poll / 재전송 / 타임아웃
    vnc.poll();                // 대기 중인 TX/FramebufferUpdateRequest 즉시 플러시
    lv_timer_handler();
}