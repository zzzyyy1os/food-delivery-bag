/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "spi.h"
#include "usart.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <string.h>

#include "config.h"
#include "nrf24l01.h"
#include "pn532.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define KEY_DEBOUNCE_MS		20
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
/* 按键消抖 */
static uint8_t KeyStable = 0;			/* 消抖后的按键状�?�：0=松开�?1=按下 */
static uint8_t KeyRawLast = 0;			/* 上次采样的原始电�? */
static uint32_t KeyChangeTick = 0;		/* 原始电平发生变化的时�? */

/* 从机选择：默认�?�定第一个UID，每按一次键点亮当前选定的从机，然后把�?�择移到下一�? */
static uint8_t SelectIndex = 0;
static uint8_t SlaveLit[SLAVE_COUNT] = {0};		/* 各从机LED是否已点�? */

/* PN532读卡 */
static uint8_t Pn532Ready = 0;			/* 模块是否已初始化成功 */
static uint8_t Pn532ErrCount = 0;		/* 连续通信错误次数 */
static uint32_t Pn532InitTick = 0;		/* 上次尝试初始化的时刻 */
static uint32_t Pn532PollTick = 0;		/* 下次允许寻卡的时�? */
static uint8_t LastUid[NRF_APP_UID_MAX] = {0};	/* 上次读到的卡片UID */
static uint8_t LastUidLen = 0;			/* 上次读到的UID长度�?0表示当前无卡 */
static uint32_t LastUidTick = 0;		/* 上次读到卡片的时�? */

/* 主控LED闪烁提示 */
static uint8_t BlinkCount = 0;			/* 剩余翻转次数�?0表示不闪�? */
static uint32_t BlinkTick = 0;			/* 上次翻转的时�? */
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
/* 调试输出：USART1接电脑，115200 8N1 */
static void DbgPrint(const char *Str)
{
  uint16_t Len = 0;

  while (Str[Len] != '\0')
  {
    Len ++;
  }

  HAL_UART_Transmit(&huart1, (uint8_t *)Str, Len, 100);
}

static void DbgPrintInt(int32_t Value)
{
  char Buf[12];
  char Out[12];
  uint8_t n = 0;
  uint8_t i;
  uint32_t v;
  uint8_t neg = 0;

  if (Value < 0)
  {
    neg = 1;
    v = (uint32_t)(-Value);
  }
  else
  {
    v = (uint32_t)Value;
  }

  do
  {
    Buf[n ++] = (char)('0' + (v % 10u));
    v /= 10u;
  } while (v != 0u);

  if (neg)
  {
    Buf[n ++] = '-';
  }

  for (i = 0; i < n; i ++)
  {
    Out[i] = Buf[n - 1u - i];
  }

  HAL_UART_Transmit(&huart1, (uint8_t *)Out, n, 100);
}

static void DbgPrintHex(const char *Tag, const uint8_t *Data, uint8_t Len)
{
  static const char Hex[] = "0123456789ABCDEF";
  char Line[64];
  uint16_t n = 0;
  uint8_t i;

  while ((*Tag != '\0') && (n < (sizeof(Line) - 2u)))
  {
    Line[n ++] = *Tag;
    Tag ++;
  }

  for (i = 0; (i < Len) && (i < NRF_APP_UID_MAX) && ((n + 3u) <= (sizeof(Line) - 2u)); i ++)
  {
    Line[n ++] = ' ';
    Line[n ++] = Hex[Data[i] >> 4];
    Line[n ++] = Hex[Data[i] & 0x0F];
  }

  Line[n ++] = '\r';
  Line[n ++] = '\n';

  HAL_UART_Transmit(&huart1, (uint8_t *)Line, n, 100);
}

/**
  * @brief  向指定UID的从机发送一条LED命令
  * @param  Cmd 命令，NRF_CMD_LED_ON或NRF_CMD_LED_OFF
  * @param  Uid 目标从机的UID
  * @retval 1 发�?�成功，0 发�?�失�?
  */
static uint8_t SendLedCmd(uint8_t Cmd, const uint8_t *Uid)
{
  uint8_t Retry;
  uint8_t i;
  uint8_t Result = 0;

  NRF24L01_TxPacket[NRF_APP_CMD_INDEX] = Cmd;
  NRF24L01_TxPacket[NRF_APP_UID_LEN_INDEX] = SLAVE_UID_LEN;

  for (i = 0; i < NRF_APP_UID_MAX; i ++)
  {
    NRF24L01_TxPacket[NRF_APP_UID_OFFSET + i] = (i < SLAVE_UID_LEN) ? Uid[i] : 0;
  }

  for (Retry = 0; Retry < 3; Retry ++)
  {
    Result = NRF24L01_Send();
    if (Result == 1)
    {
      break;
    }
    HAL_Delay(10);
  }

  /* 返回值同NRF24L01_Send�?1=收到从机射频ACK�?2=重发耗尽�?3=状�?�异常，4=超时 */
  return Result;
}

/**
  * @brief  判断卡片UID是否与指定从机的配置UID一致
  * @param  Uid 实际读到的UID
  * @param  Len 实际读到的UID长度；短于SLAVE_UID_LEN时按0补足后比较
  * @param  Index 从机下标
  * @retval 1 匹配，0 不匹配
  */
static uint8_t UidMatchesSlave(const uint8_t *Uid, uint8_t Len, uint8_t Index)
{
  uint8_t j;
  uint8_t Byte;

  for (j = 0; j < SLAVE_UID_LEN; j ++)
  {
    Byte = (j < Len) ? Uid[j] : 0u;

    if (SlaveUidList[Index][j] != Byte)
    {
      return 0u;
    }
  }

  return 1u;
}

/**
  * @brief  在SlaveUidList中查找卡片UID，长度不足SLAVE_UID_LEN时按0补齐后比较
  * @retval 从机下标，未找到返回-1
  */
static int8_t FindSlaveIndex(const uint8_t *Uid, uint8_t Len)
{
  uint8_t i;

  for (i = 0; i < SLAVE_COUNT; i ++)
  {
    if (UidMatchesSlave(Uid, Len, i) != 0u)
    {
      return (int8_t)i;
    }
  }

  return -1;
}

/**
  * @brief  启动主控LED闪烁：亮�?3次，每次100ms
  * @note   翻转由SysTick回调完成，不会因为PN532寻卡阻塞而卡�?
  */
static void StartLedBlink(void)
{
  BlinkTick = HAL_GetTick();
  HAL_GPIO_WritePin(LED_GPIO_Port, LED_Pin, GPIO_PIN_SET);
  BlinkCount = 5;
}

/**
  * @brief  启动主控LED闪烁指定时长，每100ms翻转一次，结束后自动熄灭
  * @param  DurationMs 闪烁总时长，毫秒
  * @note   由SysTick回调驱动，不会阻塞调用者（PN532寻卡期间也能正常闪烁）
  */
static void StartLedBlinkMs(uint16_t DurationMs)
{
  uint16_t Toggles = (uint16_t)(DurationMs / 100u);

  if (Toggles == 0u)
  {
    Toggles = 1u;
  }
  if (Toggles > 250u)
  {
    Toggles = 250u;
  }

  BlinkTick = HAL_GetTick();
  HAL_GPIO_WritePin(LED_GPIO_Port, LED_Pin, GPIO_PIN_SET);
  BlinkCount = (uint8_t)Toggles;
}

/**
  * @brief  SysTick回调，每1ms执行�?次，用于驱动LED闪烁
  */
void HAL_SYSTICK_Callback(void)
{
  if (BlinkCount == 0U)
  {
    return;
  }

  if ((HAL_GetTick() - BlinkTick) < 100U)
  {
    return;
  }

  BlinkTick = HAL_GetTick();
  BlinkCount --;

  if (BlinkCount == 0U)
  {
    HAL_GPIO_WritePin(LED_GPIO_Port, LED_Pin, GPIO_PIN_RESET);
  }
  else
  {
    HAL_GPIO_WritePin(LED_GPIO_Port, LED_Pin, (BlinkCount & 1U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
  }
}

/**
  * @brief  PN532通信异常恢复：复位串口外设并重新初始化模�?
  */
static void Pn532Recover(void)
{
  HAL_UART_DeInit(&huart2);
  MX_USART2_UART_Init();

  Pn532ErrCount = 0;
  Pn532InitTick = HAL_GetTick();
  Pn532PollTick = HAL_GetTick() + 400;

  /* 重新初始化模块，配置好SAM和被动寻卡重试次�? */
  Pn532Ready = (pn532_init() == PN532_OK) ? 1U : 0U;

  if (Pn532Ready)
  {
    DbgPrint("[Debug] PN532 recover ok\r\n");
  }
  else
  {
    DbgPrint("[Debug] PN532 recover fail\r\n");
  }
}
/* 上位机命令：USART1或USART3接收，帧格式 AA x FF 或 BB x FF 加回车换行，x为1..SLAVE_COUNT */
#define HOST_RX_RING_SIZE		128u
#define HOST_CMD_LINE_SIZE		32u
#define HOST_BLINK_TOTAL_MS		5000u		/* 闪烁总时长 */
#define HOST_BLINK_HALF_MS		250u		/* 亮/灭各持续的时间 */

/* 每个接收端口独立的环形缓冲区和命令行缓冲区：中断写入，主循环读取 */
typedef struct
{
  volatile uint8_t Ring[HOST_RX_RING_SIZE];
  volatile uint16_t Head;
  volatile uint16_t Tail;
  uint8_t Byte;
  char Line[HOST_CMD_LINE_SIZE];
  uint8_t Len;
} HostRxPort_t;

static HostRxPort_t HostPort1;		/* USART1，调试串口，也可用于下发测试命令 */
static HostRxPort_t HostPort3;		/* USART3，上位机命令串口 */

/**
  * @brief  把接收到的字节放入端口环形缓冲区
  * @param  Port 接收端口
  */
static void HostRxPush(HostRxPort_t *Port)
{
  uint16_t Next = (uint16_t)((Port->Head + 1u) % HOST_RX_RING_SIZE);

  if (Next != Port->Tail)
  {
    Port->Ring[Port->Head] = Port->Byte;
    Port->Head = Next;
  }
}

/**
  * @brief  启动端口的单字节中断接收
  * @param  Port 接收端口
  * @param  huart 对应的串口句柄
  */
static void HostRxStart(HostRxPort_t *Port, UART_HandleTypeDef *huart)
{
  (void)HAL_UART_Receive_IT(huart, &Port->Byte, 1);
}

/**
  * @brief  AA命令：让指定从机LED闪烁5秒后熄灭
  * @param  SlaveNo 从机编号，1..SLAVE_COUNT
  */
static void HostCmdBlinkSlave(uint8_t SlaveNo)
{
  uint8_t Index = (uint8_t)(SlaveNo - 1u);
  uint32_t StartTick = HAL_GetTick();
  uint8_t On = 1;
  uint8_t SendResult;
  uint8_t FailCount = 0;

  DbgPrint("[Message] CMD AA blink slave ");
  DbgPrintInt((int32_t)SlaveNo);
  DbgPrint("\r\n");

  while ((HAL_GetTick() - StartTick) < HOST_BLINK_TOTAL_MS)
  {
    SendResult = SendLedCmd(On ? NRF_CMD_LED_ON : NRF_CMD_LED_OFF, SlaveUidList[Index]);

    if (SendResult != 1)
    {
      FailCount ++;
    }

    HAL_Delay(HOST_BLINK_HALF_MS);
    On = (uint8_t)(!On);
  }

  /* 闪烁结束后确保LED熄灭 */
  SendResult = SendLedCmd(NRF_CMD_LED_OFF, SlaveUidList[Index]);

  if (SendResult != 1)
  {
    FailCount ++;
  }

  SlaveLit[Index] = 0;
  DbgPrint("[Message] CMD AA done, slave LED off, RF errors: ");
  DbgPrintInt((int32_t)FailCount);
  DbgPrint("\r\n");
}

/**
  * @brief  BB命令扫到非目标卡时，向USART3和USART1发送通知帧 CCFF 加回车换行
  */
static void HostCmdSendCc(void)
{
  static const char Cc[] = "CCFF\r\n";

  (void)HAL_UART_Transmit(&huart3, (uint8_t *)Cc, (uint16_t)(sizeof(Cc) - 1u), 100);
  (void)HAL_UART_Transmit(&huart1, (uint8_t *)Cc, (uint16_t)(sizeof(Cc) - 1u), 100);
}

/**
  * @brief  BB命令刷到目标卡时，向USART3和USART1发送通知帧 SSFF 加回车换行
  */
static void HostCmdSendSs(void)
{
  static const char Ss[] = "SSFF\r\n";

  (void)HAL_UART_Transmit(&huart3, (uint8_t *)Ss, (uint16_t)(sizeof(Ss) - 1u), 100);
  (void)HAL_UART_Transmit(&huart1, (uint8_t *)Ss, (uint16_t)(sizeof(Ss) - 1u), 100);
}

/* BB命令等待状态：每个从机一位，1表示正在等待该从机的卡 */
static uint8_t HostBbWait[SLAVE_COUNT] = {0};
static uint32_t HostBbTick = 0;

/**
  * @brief  是否有BB命令正在等待卡片
  * @retval 1 有等待中的目标，0 没有
  */
static uint8_t HostBbWaiting(void)
{
  uint8_t i;

  for (i = 0; i < SLAVE_COUNT; i++)
  {
    if (HostBbWait[i] != 0u)
    {
      return 1u;
    }
  }

  return 0u;
}

/**
  * @brief  BB命令：点亮指定从机LED并登记等待该从机的卡
  * @param  SlaveNo 从机编号，1..SLAVE_COUNT
  * @note   不阻塞，可同时登记多个从机；主循环统一寻卡，扫到哪个就熄灭哪个
  */
static void HostCmdScanAndOff(uint8_t SlaveNo)
{
  uint8_t Index = (uint8_t)(SlaveNo - 1u);
  uint8_t SendResult;

  DbgPrint("[Message] CMD BB light slave ");
  DbgPrintInt((int32_t)SlaveNo);
  DbgPrint(", waiting for its card\r\n");

  SendResult = SendLedCmd(NRF_CMD_LED_ON, SlaveUidList[Index]);

  if (SendResult == 1)
  {
    SlaveLit[Index] = 1;
    DbgPrint("[Message] LED ON send ok, RF ACK received\r\n");
  }
  else
  {
    DbgPrint("[Message] LED ON send failed, code ");
    DbgPrintInt((int32_t)SendResult);
    DbgPrint("\r\n");
  }

  HostBbWait[Index] = 1u;
  HostBbTick = HAL_GetTick();

  /* 目标卡已经放在读头上时，清掉去重记录，让主循环立刻处理这张卡 */
  if ((LastUidLen != 0u) && (UidMatchesSlave(LastUid, LastUidLen, Index) != 0u))
  {
    LastUidLen = 0;
  }
}

/**
  * @brief  跳过命令行中的空格
  */
static const char *HostCmdSkipSpace(const char *Text)
{
  while (*Text == ' ')
  {
    Text ++;
  }

  return Text;
}

/**
  * @brief  解析并执行一条上位机命令
  * @param  Line 已去掉回车换行的命令行
  */
static void HostCmdHandleLine(const char *Line)
{
  const char *Text = HostCmdSkipSpace(Line);
  uint8_t Cmd;
  uint8_t SlaveNo;

  if (*Text == '\0')
  {
    return;
  }

  if (((Text[0] == 'A') || (Text[0] == 'a')) && ((Text[1] == 'A') || (Text[1] == 'a')))
  {
    Cmd = 'A';
  }
  else if (((Text[0] == 'B') || (Text[0] == 'b')) && ((Text[1] == 'B') || (Text[1] == 'b')))
  {
    Cmd = 'B';
  }
  else
  {
    DbgPrint("[Debug] host cmd header invalid\r\n");
    return;
  }

  Text = HostCmdSkipSpace(Text + 2);

  if ((Text[0] < '1') || (Text[0] > '9'))
  {
    DbgPrint("[Debug] host cmd slave number invalid\r\n");
    return;
  }

  SlaveNo = (uint8_t)(Text[0] - '0');
  Text = HostCmdSkipSpace(Text + 1);

  if (((Text[0] != 'F') && (Text[0] != 'f')) || ((Text[1] != 'F') && (Text[1] != 'f')))
  {
    DbgPrint("[Debug] host cmd tail invalid\r\n");
    return;
  }

  Text = HostCmdSkipSpace(Text + 2);

  if (*Text != '\0')
  {
    DbgPrint("[Debug] host cmd trailing data\r\n");
    return;
  }

  if (SlaveNo > SLAVE_COUNT)
  {
    DbgPrint("[Debug] host cmd slave out of range\r\n");
    return;
  }

  DbgPrint("[Message] host cmd received: ");
  DbgPrint((Cmd == 'A') ? "AA" : "BB");
  DbgPrintInt((int32_t)SlaveNo);
  DbgPrint("\r\n");

  if (Cmd == 'A')
  {
    HostCmdBlinkSlave(SlaveNo);
  }
  else
  {
    HostCmdScanAndOff(SlaveNo);
  }
}

/**
  * @brief  取出指定端口环形缓冲区的数据并解析命令
  * @param  Port 接收端口
  */
static void HostCmdPollPort(HostRxPort_t *Port)
{
  while (Port->Tail != Port->Head)
  {
    char Ch = (char)Port->Ring[Port->Tail];

    /* USART3收到的原始数据转发到USART1，方便在调试串口上监视 */
    if (Port == &HostPort3)
    {
      (void)HAL_UART_Transmit(&huart1, (uint8_t *)&Ch, 1u, 10u);
    }

    Port->Tail = (uint16_t)((Port->Tail + 1u) % HOST_RX_RING_SIZE);

    if (Ch == '\n')
    {
      if ((Port->Len > 0u) && (Port->Line[Port->Len - 1u] == '\r'))
      {
        Port->Len --;
      }

      Port->Line[Port->Len] = '\0';
      HostCmdHandleLine(Port->Line);
      Port->Len = 0;
    }
    else if (Ch != '\r')
    {
      if (Port->Len < (HOST_CMD_LINE_SIZE - 1u))
      {
        Port->Line[Port->Len] = Ch;
        Port->Len ++;
      }
      else
      {
        /* 超长行直接丢弃 */
        Port->Len = 0;
      }
    }
  }
}

/**
  * @brief  处理USART1和USART3两个端口的命令，需在主循环中周期调用
  */
static void HostCmdPoll(void)
{
  HostCmdPollPort(&HostPort1);
  HostCmdPollPort(&HostPort3);
}

/**
  * @brief  USART1/USART3接收完成回调：存入对应端口的环形缓冲区并重新开启接收
  */
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
  if (huart->Instance == USART1)
  {
    HostRxPush(&HostPort1);
    HostRxStart(&HostPort1, &huart1);
  }
  else if (huart->Instance == USART3)
  {
    HostRxPush(&HostPort3);
    HostRxStart(&HostPort3, &huart3);
  }
}

/**
  * @brief  USART1/USART3接收错误回调：清除错误并重新开启接收
  */
void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
  if (huart->Instance == USART1)
  {
    __HAL_UART_CLEAR_OREFLAG(huart);
    HostRxStart(&HostPort1, &huart1);
  }
  else if (huart->Instance == USART3)
  {
    __HAL_UART_CLEAR_OREFLAG(huart);
    HostRxStart(&HostPort3, &huart3);
  }
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{
  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_SPI1_Init();
  MX_USART1_UART_Init();
  MX_USART2_UART_Init();
  MX_USART3_UART_Init();
  /* USER CODE BEGIN 2 */
  NRF24L01_Init();

  /* 开启USART1和USART3中断接收，两个串口都可以接收上位机命令 */
  HostRxStart(&HostPort1, &huart1);
  HostRxStart(&HostPort3, &huart3);

  /* 主控LED为高电平点亮，上电默认熄�? */
  HAL_GPIO_WritePin(LED_GPIO_Port, LED_Pin, GPIO_PIN_RESET);

  /* 初始化PN532，失败时在主循环里定时重�? */
  DbgPrint("[Debug] boot\r\n");

  if (pn532_init() == PN532_OK)
  {
    Pn532Ready = 1;
    DbgPrint("[Debug] PN532 ready\r\n");
  }
  else
  {
    DbgPrint("[Debug] PN532 init fail\r\n");
  }
  Pn532InitTick = HAL_GetTick();
  Pn532PollTick = HAL_GetTick();

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
    uint8_t KeyRaw;
    uint8_t KeyPressed;

    /* 读取按键原始电平：外部下拉，不按为低电平，按下为高电�? */
    KeyRaw = (HAL_GPIO_ReadPin(KEY_GPIO_Port, KEY_Pin) == GPIO_PIN_SET) ? 1U : 0U;
    KeyPressed = 0;

    /* 处理上位机USART3命令 */
    HostCmdPoll();

    /* 消抖：原始电平变化时重新计时，稳定超过KEY_DEBOUNCE_MS后才更新按键状�?? */
    if (KeyRaw != KeyRawLast)
    {
      KeyRawLast = KeyRaw;
      KeyChangeTick = HAL_GetTick();
    }
    else if (KeyRaw != KeyStable && (HAL_GetTick() - KeyChangeTick) >= KEY_DEBOUNCE_MS)
    {
      KeyStable = KeyRaw;
      KeyPressed = KeyStable;
    }

    /* 按下按键：点亮当前�?�定的从机，再把选择移到下一个UID */
    if (KeyPressed)
    {
      uint8_t SendResult;

      DbgPrintHex("[Message] KEY target UID:", SlaveUidList[SelectIndex], SLAVE_UID_LEN);

      SendResult = SendLedCmd(NRF_CMD_LED_ON, SlaveUidList[SelectIndex]);

      if (SendResult == 1)
      {
        SlaveLit[SelectIndex] = 1;
        DbgPrint("[Message] LED ON send ok, RF ACK received\r\n");
      }
      else
      {
        DbgPrint("[Message] LED ON send failed, code ");
        DbgPrintInt((int32_t)SendResult);
        DbgPrint("\r\n");
      }

      SelectIndex ++;
      if (SelectIndex >= SLAVE_COUNT)
      {
        SelectIndex = 0;
      }
    }

    /* PN532初始化失败或通信异常时，定时恢复 */
    if (!Pn532Ready)
    {
      if ((HAL_GetTick() - Pn532InitTick) >= 3000)
      {
        Pn532Recover();
      }
    }
    else if ((int32_t)(HAL_GetTick() - Pn532PollTick) >= 0)
    {
      pn532_target_t Target;
      pn532_status_t Result;

      Result = pn532_list_passive_target(&Target);

      if (Result == PN532_OK)
      {
        uint8_t Same;

        Pn532ErrCount = 0;
        /* 读完卡后停顿�?会再寻卡，避免射频场连续�?活导致模块卡�? */
        Pn532PollTick = HAL_GetTick() + 400;
        LastUidTick = HAL_GetTick();
        Same = (LastUidLen == Target.uid_len) && (memcmp(LastUid, Target.uid, Target.uid_len) == 0);

        /* 只在换了�?张卡时处理，避免同一张卡停留在读头上时反复触�? */
        if (!Same)
        {
          int8_t Index;

          DbgPrintHex("[Message] UID:", Target.uid, Target.uid_len);
          memcpy(LastUid, Target.uid, Target.uid_len);
          LastUidLen = Target.uid_len;

          Index = FindSlaveIndex(Target.uid, Target.uid_len);

          if ((Index >= 0) && (HostBbWait[Index] != 0u))
          {
            uint8_t SendResult;

            /* 是BB命令正在等待的卡：熄灭该从机LED并结束它的等待 */
            SendResult = SendLedCmd(NRF_CMD_LED_OFF, SlaveUidList[Index]);

            if (SendResult == 1)
            {
              SlaveLit[Index] = 0;
              DbgPrint("[Message] CMD BB matched, LED OFF send ok\r\n");
            }
            else
            {
              DbgPrint("[Message] CMD BB matched, LED OFF send failed, code ");
              DbgPrintInt((int32_t)SendResult);
              DbgPrint("\r\n");
            }

            HostBbWait[Index] = 0;
            HostBbTick = HAL_GetTick();

            /* 已刷到目标卡：通知上位机 */
            HostCmdSendSs();
          }
          else if (HostBbWaiting())
          {
            /* 有BB命令在等待，但这张不是任何等待目标：通知并闪烁提示 */
            DbgPrint("[Message] UID not matched, keep waiting\r\n");
            HostCmdSendCc();
            StartLedBlinkMs(2000u);
            HostBbTick = HAL_GetTick();
          }
          else if ((Index >= 0) && SlaveLit[Index])
          {
            uint8_t SendResult;

            /* 是之前点亮的从机：熄灭它的LED */
            SendResult = SendLedCmd(NRF_CMD_LED_OFF, SlaveUidList[Index]);

            if (SendResult == 1)
            {
              SlaveLit[Index] = 0;
              DbgPrint("[Message] LED OFF send ok, RF ACK received\r\n");
            }
            else
            {
              DbgPrint("[Message] LED OFF send failed, code ");
              DbgPrintInt((int32_t)SendResult);
              DbgPrint("\r\n");
            }
          }
          else if (Index >= 0)
          {
            /* 已配置的从机卡，但该从机LED当前没有点亮 */
            DbgPrint("[Message] UID matched slave ");
            DbgPrintInt((int32_t)(Index + 1));
            DbgPrint(", but its LED is not lit, blink\r\n");
            StartLedBlink();
          }
          else
          {
            /* 未配置的卡：主控LED闪烁提示 */
            DbgPrint("[Message] UID unknown, blink\r\n");
            StartLedBlink();
          }
        }
      }
      else if (Result == PN532_ERR_NO_CARD)
      {
        Pn532ErrCount = 0;
        Pn532PollTick = HAL_GetTick() + 200;

        /* 有BB等待时，每5秒提示一次：模块通信正常但没检测到卡 */
        if (HostBbWaiting() && ((HAL_GetTick() - HostBbTick) >= 5000u))
        {
          HostBbTick = HAL_GetTick();
          DbgPrint("[Debug] BB waiting: PN532 reports no card\r\n");
        }

        /* 卡片离开�?段时间后清除记录，同�?张卡可以再次触发 */
        if ((LastUidLen != 0) && ((HAL_GetTick() - LastUidTick) >= 500))
        {
          LastUidLen = 0;
        }
      }
      else
      {
        /* 通信异常：暂停一会，连续两次失败就复位串口并重新初始化模�? */
        Pn532ErrCount ++;
        Pn532PollTick = HAL_GetTick() + 300;

        DbgPrint("[Debug] PN532 err ");
        DbgPrintInt((int32_t)Result);
        DbgPrint("\r\n");

        if (Pn532ErrCount >= 2U)
        {
          Pn532Recover();
        }
      }
    }

    /* LED闪烁由SysTick回调驱动，这里不再处�? */
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_NONE;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_0) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}

#ifdef  USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
