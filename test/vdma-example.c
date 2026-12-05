// main.c
//

#include <stdio.h>
#include "xil_cache.h"
#include "xil_printf.h"
#include "xaxivdma.h"
#include "xvtc.h"
#include "xgpio.h"
#include "xparameters.h"
#include "xscutimer.h"
#include "xscugic.h"
#include "xil_exception.h"

#include "sleep.h"
#include "lvgl.h"



/* 장치 ID 및 인터럽트 ID (Vitis Classic 기준) */
#define TIMER_DEVICE_ID     XPAR_XSCUTIMER_0_DEVICE_ID
#define INTC_DEVICE_ID      XPAR_SCUGIC_SINGLE_DEVICE_ID
#define TIMER_IRPT_INTR     XPAR_SCUTIMER_INTR
#define MM2S_INTR_ID    	XPAR_FABRIC_AXI_VDMA_0_MM2S_INTROUT_INTR

/* SCU Timer 클럭 = CPU_CLK / 2 -> 1ms 주기 로드 값 계산 */
#define TIMER_LOAD_VALUE    ((XPAR_CPU_CORTEXA9_0_CPU_CLK_FREQ_HZ / 2 / 1000) - 1)

static XScuTimer TimerInstance;
static XScuGic IntcInstance;

extern XAxiVdma VdmaInst; // 기존에 초기화해 둔 VDMA 인스턴스



/* 1ms마다 호출되는 타이머 인터럽트 핸들러 */
static void TimerIntrHandler(void *CallBackRef)
{
    XScuTimer *TimerInstancePtr = (XScuTimer *)CallBackRef;

    if (XScuTimer_IsExpired(TimerInstancePtr)) {
        XScuTimer_ClearInterruptStatus(TimerInstancePtr);
        lv_tick_inc(1); // LVGL 시스템 틱 1ms 증가
    }
}


static volatile int vdma_flush_pending = 0;
static lv_display_t * pending_disp = NULL;

volatile int FrameDoneFlag = 0;

// MM2S 완료 시 실행될 인터럽트 서비스 루틴(ISR)
void MM2S_CallBack(void *CallbackRef, u32 Mask) {
    if (Mask & XAXIVDMA_IXR_FRMCNT_MASK) {
        // 프레임 전송 완료 시 처리할 작업
    	FrameDoneFlag = 1;
    }

    if (vdma_flush_pending && pending_disp != NULL) {
		vdma_flush_pending = 0;
		lv_display_flush_ready(pending_disp);
	}
}

// 에러 발생 시 실행될 ISR
void MM2S_ErrorCallBack(void *CallbackRef, u32 Mask) {
    if (Mask & XAXIVDMA_IXR_ERROR_MASK) {
        // 에러 복구 처리
    	xil_printf("VDMA MM2S Error! Mask: 0x%x\r\n", Mask);
    }
}





/* ScuTimer 및 GIC 인터럽트 초기화 */
int init_lvgl_tick_timer(void)
{
    int Status;
    XScuTimer_Config *TimerConfigPtr;
    XScuGic_Config *IntcConfigPtr;

    /* ScuTimer 초기화 */
    TimerConfigPtr = XScuTimer_LookupConfig(TIMER_DEVICE_ID);
    Status = XScuTimer_CfgInitialize(&TimerInstance, TimerConfigPtr, TimerConfigPtr->BaseAddr);
    if (Status != XST_SUCCESS) return XST_FAILURE;

    /* GIC(인터럽트 컨트롤러) 초기화 */
    IntcConfigPtr = XScuGic_LookupConfig(INTC_DEVICE_ID);
    Status = XScuGic_CfgInitialize(&IntcInstance, IntcConfigPtr, IntcConfigPtr->CpuBaseAddress);
    if (Status != XST_SUCCESS) return XST_FAILURE;

    /* ARM 예외 처리 테이블에 GIC 핸들러 등록 */
    Xil_ExceptionInit();
    Xil_ExceptionRegisterHandler(XIL_EXCEPTION_ID_IRQ_INT,
                                 (Xil_ExceptionHandler)XScuGic_InterruptHandler,
                                 &IntcInstance);

    // GIC에 VDMA 핸들러 연결 (Xilinx 기본 제공 핸들러 사용)
	Status = XScuGic_Connect(&IntcInstance, MM2S_INTR_ID,
				(Xil_InterruptHandler)XAxiVdma_ReadIntrHandler, &VdmaInst);
	if (Status != XST_SUCCESS) return XST_FAILURE;

    /* 타이머 인터럽트 연결 및 활성화 */
    Status = XScuGic_Connect(&IntcInstance, TIMER_IRPT_INTR,
                             (Xil_ExceptionHandler)TimerIntrHandler,
                             (void *)&TimerInstance);
    if (Status != XST_SUCCESS) return XST_FAILURE;

    //
    Xil_ExceptionEnable();

    {
    	int Status;
		XAxiVdma_FrameCounter FrameCfg;

		/* 1. 매 프레임(1프레임)마다 인터럽트가 발생하도록 Frame Counter 설정 */
		FrameCfg.ReadFrameCount = 1;
		FrameCfg.ReadDelayTimerCount = 0;
		Status = XAxiVdma_SetFrameCounter(&VdmaInst, &FrameCfg);
		if (Status != XST_SUCCESS) return XST_FAILURE;
    }
    // GIC에서 해당 인터럽트 번호 활성화
    XScuGic_Enable(&IntcInstance, TIMER_IRPT_INTR);
    XScuGic_Enable(&IntcInstance, MM2S_INTR_ID);
    // VDMA 드라이버에 사용자 콜백 함수 등록
	XAxiVdma_SetCallBack(&VdmaInst, XAXIVDMA_HANDLER_GENERAL,
				(void *)MM2S_CallBack, (void *)&VdmaInst, XAXIVDMA_READ);
	XAxiVdma_SetCallBack(&VdmaInst, XAXIVDMA_HANDLER_ERROR,
				(void *)MM2S_ErrorCallBack, (void *)&VdmaInst, XAXIVDMA_READ);
    // VDMA 내부 MM2S 인터럽트 마스크 활성화 (예: 프레임 카운트 및 에러)
    XAxiVdma_IntrEnable(&VdmaInst, XAXIVDMA_IXR_ALL_MASK, XAXIVDMA_READ);

    // Timer
    XScuTimer_EnableInterrupt(&TimerInstance);
    /* Auto-Reload 활성화 및 1ms 로드 후 시작 */
    XScuTimer_EnableAutoReload(&TimerInstance);
    XScuTimer_LoadTimer(&TimerInstance, TIMER_LOAD_VALUE);
    XScuTimer_Start(&TimerInstance);

    return XST_SUCCESS;
}

#if 0
int init_vdma_read_intr(void)
{
    int Status;
    XAxiVdma_FrameCounter FrameCfg;

    /* 1. 매 프레임(1프레임)마다 인터럽트가 발생하도록 Frame Counter 설정 */
    FrameCfg.ReadFrameCount = 1;
    FrameCfg.ReadDelayTimerCount = 0;
    Status = XAxiVdma_SetFrameCounter(&VdmaInst, &FrameCfg);
    if (Status != XST_SUCCESS) return XST_FAILURE;

    /* 2. VDMA 드라이버에 사용자 콜백 등록 */
    XAxiVdma_SetCallBack(&VdmaInst, XAXIVDMA_HANDLER_GENERAL,
                         VdmaReadCallBack, (void *)&VdmaInst, XAXIVDMA_READ);

    /* 3. 기존 GIC 인스턴스에 VDMA Read 인터럽트 핸들러 연결 */
    Status = XScuGic_Connect(&IntcInstance, VDMA_READ_INTR_ID,
                             (Xil_ExceptionHandler)XAxiVdma_ReadIntrHandler,
                             (void *)&VdmaInst);
    if (Status != XST_SUCCESS) return XST_FAILURE;

    /* 4. GIC 및 VDMA 프레임 카운트 인터럽트 활성화 */
    XScuGic_Enable(&IntcInstance, VDMA_READ_INTR_ID);
    XAxiVdma_IntrEnable(&VdmaInst, XAXIVDMA_IXR_FRMCNT_MASK, XAXIVDMA_READ);

    return XST_SUCCESS;
}
#endif

#if 0

// 1. GIC 및 CPU 예외 초기화 (main에서 최초 1회만 호출)
int InitGicSystem(XScuGic *GicPtr) {
    XScuGic_Config *IntcConfig = XScuGic_LookupConfig(INTC_DEV_ID);
    XScuGic_CfgInitialize(GicPtr, IntcConfig, IntcConfig->CpuBaseAddress);

    Xil_ExceptionInit();
    Xil_ExceptionRegisterHandler(XIL_EXCEPTION_ID_INT,
                (Xil_ExceptionHandler)XScuGic_InterruptHandler, GicPtr);
    Xil_ExceptionEnable();
    return XST_SUCCESS;
}

// 2. XScuTimer 인터럽트 연결
void SetupTimerIntr(XScuGic *GicPtr, XScuTimer *TimerPtr) {
    // GIC에 타이머 핸들러 연결 및 활성화
    XScuGic_Connect(GicPtr, TIMER_IRPT_INTR,
                (Xil_ExceptionHandler)TimerIntrHandler, (void *)TimerPtr);
    XScuGic_Enable(GicPtr, TIMER_IRPT_INTR);

    // 타이머 내부 인터럽트 활성화
    XScuTimer_EnableInterrupt(TimerPtr);
}

// 3. VDMA 인터럽트 연결
void SetupVdmaIntr(XScuGic *GicPtr, XAxiVdma *VdmaPtr) {
    // 콜백 먼저 등록 (안전성 확보)
    XAxiVdma_SetCallBack(VdmaPtr, XAXIVDMA_HANDLER_GENERAL,
                (void *)MM2S_CallBack, (void *)VdmaPtr, XAXIVDMA_READ);
    XAxiVdma_SetCallBack(VdmaPtr, XAXIVDMA_HANDLER_ERROR,
                (void *)MM2S_ErrorCallBack, (void *)VdmaPtr, XAXIVDMA_READ);

    // GIC에 VDMA 핸들러 연결 및 활성화
    XScuGic_Connect(GicPtr, MM2S_INTR_ID,
                (Xil_InterruptHandler)XAxiVdma_ReadIntrHandler, (void *)VdmaPtr);
    XScuGic_Enable(GicPtr, MM2S_INTR_ID);

    // VDMA 내부 인터럽트 마스크 활성화
    XAxiVdma_IntrEnable(VdmaPtr, XAXIVDMA_IXR_FRMCNT_MASK | XAXIVDMA_IXR_ERROR_MASK, XAXIVDMA_READ);
}

#endif


/* 해상도 및 프레임버퍼 설정 */
#define DISP_HOR_RES    1280
#define DISP_VER_RES    720
#define BYTES_PER_PIXEL 4     // 32-bit (ARGB8888 / XRGB8888)
#define FRAME_SIZE      (DISP_HOR_RES * DISP_VER_RES) // u32 기준 픽셀 개수

/* 64-byte 정렬된 Double Frame Buffer (캐시 라인 정렬 및 AXI 버스트 최적화) */
u32 frame0[FRAME_SIZE] __attribute__ ((aligned(64)));
u32 frame1[FRAME_SIZE] __attribute__ ((aligned(64)));



/* 1. VDMA Flush 콜백 함수 */
static void my_disp_flush(lv_display_t * disp, const lv_area_t * area, uint8_t * px_map)
{
#if 1
	if (lv_display_flush_is_last(disp)) {
		/* 캐시 내용을 DDR로 반영 */
		Xil_DCacheFlushRange((INTPTR)px_map, sizeof(frame0));

		/* 다음 VSync에 출력할 버퍼 예약 */
		if (px_map == (uint8_t *)frame0) {
			XAxiVdma_StartParking(&VdmaInst, 0, XAXIVDMA_READ);
		} else {
			XAxiVdma_StartParking(&VdmaInst, 1, XAXIVDMA_READ);
		}

		/* 여기서 flush_ready를 바로 부르지 않고 인터럽트를 기다림 */
		pending_disp = disp;
		vdma_flush_pending = 1;
	} else {
		lv_display_flush_ready(disp);
	}
#else
#if 0
    /* [필수] Zynq PS의 D-Cache 내용을 DDR로 밀어내야 VDMA가 깨지지 않은 화면을 읽음 */
	Xil_DCacheFlushRange((INTPTR)px_map, sizeof(frame0));
#else
	/* 변경된 Y 범위(y1 ~ y2)만 부분 Flush */
	uint32_t offset = area->y1 * DISP_HOR_RES * 4;
	uint32_t size   = (area->y2 - area->y1 + 1) * DISP_HOR_RES * 4;
	Xil_DCacheFlushRange((INTPTR)(px_map + offset), size);
#endif

    /* 렌더링이 끝난 버퍼를 VDMA 출력(Park) 대상으로 전환 */
    if (px_map == (uint8_t *)frame0) {
        XAxiVdma_StartParking(&VdmaInst, 0, XAXIVDMA_READ);
    } else {
        XAxiVdma_StartParking(&VdmaInst, 1, XAXIVDMA_READ);
    }

    /* LVGL에 프레임 출력 완료 알림 */
    lv_display_flush_ready(disp);
#endif
}

/* 2. 애니메이션 콜백 함수들 */
static void anim_x_cb(void * var, int32_t v)
{
    lv_obj_set_x((lv_obj_t *)var, v);
}

static void anim_bar_cb(void * var, int32_t v)
{
    lv_bar_set_value((lv_obj_t *)var, v, LV_ANIM_OFF);
}

/* 3. 간단한 애니메이션 UI 구성 */
void create_simple_anim_app(void)
{
    lv_obj_t * scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x1E1E2E), 0); // 어두운 배경

    /* 상단 타이틀 라벨 */
    lv_obj_t * title = lv_label_create(scr);
    lv_label_set_text(title, "ZYNQ PS + VDMA + LVGL Animation");
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 40);

    /* 좌우로 움직이는 박스 객체 */
    lv_obj_t * box = lv_obj_create(scr);
    lv_obj_set_size(box, 120, 120);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x3B82F6), 0);
    lv_obj_set_style_radius(box, 16, 0);
    lv_obj_align(box, LV_ALIGN_LEFT_MID, 100, -40);

    /* 박스 X좌표 왕복 애니메이션 설정 */
    lv_anim_t a_box;
    lv_anim_init(&a_box);
    lv_anim_set_var(&a_box, box);
    lv_anim_set_values(&a_box, 100, DISP_HOR_RES - 220);
    lv_anim_set_duration(&a_box, 1500);                // 1.5초 동안 이동
    lv_anim_set_playback_duration(&a_box, 1500);       // 1.5초 동안 복귀
    lv_anim_set_repeat_count(&a_box, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a_box, lv_anim_path_ease_in_out);
    lv_anim_set_exec_cb(&a_box, anim_x_cb);
    lv_anim_start(&a_box);

    /* 하단 프로그레스 바 객체 */
    lv_obj_t * bar = lv_bar_create(scr);
    lv_obj_set_size(bar, 400, 24);
    lv_obj_align(bar, LV_ALIGN_CENTER, 0, 120);

    /* 바 채우기 애니메이션 설정 */
    lv_anim_t a_bar;
    lv_anim_init(&a_bar);
    lv_anim_set_var(&a_bar, bar);
    lv_anim_set_values(&a_bar, 0, 100);
    lv_anim_set_duration(&a_bar, 2000);
    lv_anim_set_repeat_count(&a_bar, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&a_bar, anim_bar_cb);
    lv_anim_start(&a_bar);
}



XVtc VtcInst;
XAxiVdma VdmaInst;


int InitVtc(u16 DeviceId)
{
    XVtc_Config *Cfg = XVtc_LookupConfig(DeviceId);
    if (!Cfg) return XST_FAILURE;

    if (XVtc_CfgInitialize(&VtcInst, Cfg, Cfg->BaseAddress) != XST_SUCCESS) {
        return XST_FAILURE;
    }

    // Vivado에서 720p 프리셋으로 설정했다면 바로 Enable 호출 가능
    XVtc_EnableGenerator(&VtcInst);
    return XST_SUCCESS;
}

int InitVdma(u16 DeviceId)
{
	int status;
    XAxiVdma_Config *Cfg = XAxiVdma_LookupConfig(DeviceId);
    if (!Cfg) {
    	xil_printf("No video DMA found for ID %d\r\n", DeviceId );
    	return XST_FAILURE;
    }

    if ((status = XAxiVdma_CfgInitialize(&VdmaInst, Cfg, Cfg->BaseAddress)) != XST_SUCCESS) {
    	xil_printf("Configuration Initialization failed, status: 0x%X\r\n", status);
        return XST_FAILURE;
    }

    XAxiVdma_DmaSetup ReadCfg = {0};
    ReadCfg.VertSizeInput       = DISP_VER_RES;
    ReadCfg.HoriSizeInput       = DISP_HOR_RES * BYTES_PER_PIXEL; // 바이트 단위
    ReadCfg.Stride              = DISP_HOR_RES * BYTES_PER_PIXEL; // 바이트 단위
    ReadCfg.FrameDelay          = 0;
    ReadCfg.EnableCircularBuf   = 0;
    ReadCfg.EnableSync          = 0;
    ReadCfg.PointNum            = 0;
    ReadCfg.EnableFrameCounter  = 0;
    ReadCfg.FixedFrameStoreAddr = 0;
    ReadCfg.FrameStoreStartAddr[0] = (UINTPTR)frame0; //FrameAddr;
    ReadCfg.FrameStoreStartAddr[1] = (UINTPTR)frame1; // (FRAME_BUFFER_ADDR2);

    if ((status = XAxiVdma_DmaConfig(&VdmaInst, XAXIVDMA_READ, &ReadCfg)) != XST_SUCCESS) {
    	xil_printf("Read channel config failed, status: 0x%X\r\n", status);
        return XST_FAILURE;
    }

    if ((status = XAxiVdma_DmaSetBufferAddr(&VdmaInst, XAXIVDMA_READ, ReadCfg.FrameStoreStartAddr)) != XST_SUCCESS) {
    	xil_printf("Read channel set buffer address failed, status: 0x%X\r\n", status);
        return XST_FAILURE;
    }

    return XAxiVdma_DmaStart(&VdmaInst, XAXIVDMA_READ);
}







/* 4. 메인 루프 예시 */
int main(void)
{
	//
	/*
	init_platform();
	*/
	xil_printf("Starting HDMI Framebuffer Output (1280x720)...\r\n");

    XGpio Gpio;
	int Status = XGpio_Initialize(&Gpio, XPAR_GPIO_0_DEVICE_ID);
	if (Status != XST_SUCCESS) {
		xil_printf("Gpio Initialization Failed\r\n");
		return XST_FAILURE;
	}
	XGpio_SetDataDirection(&Gpio, 2, 0);
	XGpio_DiscreteWrite(&Gpio, 2, 1);


    /* TODO: 기존 VDMA 및 HDMI 출력 초기화 함수 호출 */
    // init_vdma_hdmi();
	if (InitVtc(XPAR_VTC_0_DEVICE_ID) != XST_SUCCESS) {
		xil_printf("VTC Init Failed!\r\n");
		return -1;
	}

	if (InitVdma(XPAR_AXIVDMA_0_DEVICE_ID) != XST_SUCCESS) {
		xil_printf("VDMA Init Failed!\r\n");
		return -1;
	}

#if 1

    /* LVGL 초기화 */
	xil_printf("Initialize LVGL!\r\n");
    lv_init();

    /* 디스플레이 생성 및 Double Frame Buffer 등록 */
    lv_display_t * disp = lv_display_create(DISP_HOR_RES, DISP_VER_RES);
    /*
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
    */
    lv_display_set_flush_cb(disp, my_disp_flush);
    lv_display_set_buffers(disp, frame0, frame1, sizeof(frame0), /*LV_DISPLAY_RENDER_MODE_FULL*/LV_DISPLAY_RENDER_MODE_DIRECT);

    /* 애니메이션 앱 생성 */
    create_simple_anim_app();

    /* 메인 루프 (실제 제품에서는 ScuTimer 인터럽트로 lv_tick_inc(1) 호출 권장) */
    xil_printf("start LVGL main loop\r\n");

    /* 1ms Tick 타이머 시작 */
	init_lvgl_tick_timer();

	while (1) {
		/* LVGL 내부 타이머 및 렌더링 처리 (반환값은 다음 작업까지 남은 ms) */
		lv_timer_handler();
	}

    /*
    u32 ret = XAxiVdma_GetStatus(&VdmaInst, XAXIVDMA_READ);
    xil_printf("VDMA MM2S Status: 0x%08X\r\n", ret);

    while (1)
    {
        lv_timer_handler(); // LVGL 렌더링 및 애니메이션 처리
        usleep(5000);       // 5ms 대기
        lv_tick_inc(5);     // LVGL 내부 시간 5ms 증가
    }
    */

#else


    //
    uint32_t status[4] = { 1, 2, 4, 2 };
    uint32_t index = 0;

	unsigned char red = 0x00;
	unsigned char green  = 0x55;
	unsigned char blue = 0xAA;

	u8* dst = (u8 *)frame0;

    while (1)
	{
		//
		// 이후 프레임버퍼 수정 시마다 Xil_DCacheFlushRange() 호출 필요
		//
    	{
    		int x, y;
    		u32 i = 0;

    		u8 *src = (u8 *)((dst == (u8 *)frame0) ? frame1 : frame0);

    		for (y=0; y < DISP_VER_RES; y++) {
    			for (x=0; x < DISP_HOR_RES; x++) {
    				src[i++] = blue;
    				src[i++] = green;
    				src[i++] = red;
    				++i;
    			}
    		}

    		Xil_DCacheFlushRange((INTPTR)src, sizeof(frame0));
    		int index = (src == (u8 *)frame0) ? 0 : 1;
    		XAxiVdma_StartParking(&VdmaInst, index, XAXIVDMA_READ);

    		//
    		red += 8;
    		green += 8;
    		blue += 8;

    		dst = src;
    	}

		//

		XGpio_DiscreteWrite(&Gpio, 2, status[index]);
		index = (index + 1) % 4;
		usleep(500000);
	}
#endif

    return 0;
}
