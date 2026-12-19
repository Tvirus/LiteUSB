#include "liteusb_device_hal.h"
#include "liteusb_hal_cfg.h"
#include <string.h>
#include "gd32f30x.h"
#include "gd32f30x_rcu.h"
#include "gd32f30x_exti.h"
#include "usbd_lld_regs.h"




#define PACKET_BUFFER_MEMORY_SIZE  512

typedef struct
{
    uint16_t rx_mps;
    uint16_t tx_mps;

    unsigned int rx_total_len;
    unsigned int rx_remaining_len;
    uint8_t *rx_buf;

    unsigned int tx_total_len;
    unsigned int tx_remaining_len;
    const uint8_t *tx_buf;
} hal_ep_t;
static hal_ep_t hal_ep_list[LUSBD_IN_EP_MAX_NUM + 1] = {0};
static uint8_t ep0_setup_buf[sizeof(usb_setup_data_t)] __attribute__((aligned(4)));
static signed int change_addr = -1;


#define EP0_TX_ADDR  64
#define EP0_RX_ADDR  128

#define EP_TX_ADDR(ep_num)  (*(volatile uint32_t *)(USBD_RAM + ep_num * 16))
#define EP_TX_COUNT(ep_num) (*(volatile uint32_t *)(USBD_RAM + ep_num * 16 + 4))
#define EP_RX_ADDR(ep_num)  (*(volatile uint32_t *)(USBD_RAM + ep_num * 16 + 8))
#define EP_RX_COUNT(ep_num) (*(volatile uint32_t *)(USBD_RAM + ep_num * 16 + 12))


static uint16_t get_gd32_ep_type(unsigned int type)
{
    if (type == LUSBD_EP_TYPE_CONTROL)
        return EP_CONTROL;
    else if (type == LUSBD_EP_TYPE_ISOCHRONOUS)
        return EP_ISO;
    else if (type == LUSBD_EP_TYPE_BULK)
        return EP_BULK;
    else if (type == LUSBD_EP_TYPE_INTERRUPT)
        return EP_INTERRUPT;
    else
        return EP_CONTROL;
}

static inline void ep_set_rx_count(uint8_t ep_num, uint16_t count)
{
    if (62 < count)
    {
        if (count & 0x1f)
            EP_RX_COUNT(ep_num) = ((count >> 5) << 10) | 0x8000U;
        else
            EP_RX_COUNT(ep_num) = (((count >> 5) - 1) << 10) | 0x8000U;
    }
    else
    {
        EP_RX_COUNT(ep_num) = (((count + 1) & ~1) << 9);
    }
}

static inline uint16_t ep_get_rx_count(uint8_t ep_num)
{
    return (uint16_t)(EP_RX_COUNT(ep_num) & EPRCNT_CNT);
}

static inline void ep_set_tx_count(uint8_t ep_num, uint16_t count)
{
    EP_TX_COUNT(ep_num) = count;
}

static int read_ep_ram(uint8_t ep_num, uint8_t *buf, uint16_t len)
{
    volatile uint32_t *rx_ram;

    ep_num &= 0x7f;
    if (LUSBD_OUT_EP_MAX_NUM < ep_num)
        return -1;
    rx_ram = (volatile uint32_t *)(USBD_RAM + EP_RX_ADDR(ep_num) * 2);

    for (; 2 <= len; len -= 2)
    {
        *((uint16_t *)buf) = (uint16_t)(*rx_ram++);
        buf += 2;
    }
    if (0 == len)
        return 0;

    *buf = (uint8_t)(*rx_ram);
    return 0;
}

static int write_ep_ram(uint8_t ep_num, const uint8_t *buf, uint16_t len)
{
    volatile uint32_t *tx_ram;

    ep_num &= 0x7f;
    if (LUSBD_IN_EP_MAX_NUM < ep_num)
        return -1;
    tx_ram = (volatile uint32_t *)(USBD_RAM + EP_TX_ADDR(ep_num) * 2);

    for (; 2 <= len; len -= 2)
    {
        *tx_ram++ = *((uint16_t *)buf);
        buf += 2;
    }
    if (0 == len)
        return 0;

    *tx_ram = *buf;
    return 0;
}

static uint16_t get_ep_status(uint8_t dir, uint8_t ep_num)
{
    if (dir)
        return (uint16_t)(USBD_EPxCS(ep_num) & EPxCS_TX_STA);
    else
        return (uint16_t)(USBD_EPxCS(ep_num) & EPxCS_RX_STA);
}


static void reset_device(void)
{
    int i;

    memset(hal_ep_list, 0, sizeof(hal_ep_list));
    hal_ep_list[0].rx_mps = LUSBD_MAX_PACKET_SIZE_EP0;
    hal_ep_list[0].tx_mps = LUSBD_MAX_PACKET_SIZE_EP0;
    change_addr = -1;

    EP_TX_ADDR(0) = EP0_TX_ADDR;
    EP_RX_ADDR(0) = EP0_RX_ADDR;
    ep_set_tx_count(0, 0);
    ep_set_rx_count(0, LUSBD_MAX_PACKET_SIZE_EP0);
    USBD_EPxCS(0) = (uint16_t)(USBD_EPxCS(0));
    USBD_EPxCS(0) = EP_CONTROL | EPRX_VALID | EPTX_NAK;

    for (i = 1; i <= LUSBD_IN_EP_MAX_NUM; i++)
        USBD_EPxCS(i) = (USBD_EPxCS(i) & (~EPCS_MASK)) | i;

    USBD_DADDR = DADDR_USBEN;
}

int lusbd_hal_start_device(unsigned int dev_idx)
{
    uint32_t system_clock = rcu_clock_freq_get(CK_SYS);

    if (system_clock == 48000000U)
        rcu_usb_clock_config(RCU_CKUSB_CKPLL_DIV1);
    else if (system_clock == 72000000U)
        rcu_usb_clock_config(RCU_CKUSB_CKPLL_DIV1_5);
    else if (system_clock == 96000000U)
        rcu_usb_clock_config(RCU_CKUSB_CKPLL_DIV2);
    else if (system_clock == 120000000U)
        rcu_usb_clock_config(RCU_CKUSB_CKPLL_DIV2_5);
    rcu_periph_clock_enable(RCU_USBD);

    USBD_CTL = CTL_SETRST;
    USBD_CTL = 0U;
    USBD_INTF = 0U;
    USBD_BADDR = 0;
#ifdef LPM_ENABLED
    USBD_CTL = CTL_L1REQIE;
    USBD_LPMCS = LPMCS_LPMACK | LPMCS_LPMEN;
#endif
    //USBD_CTL |= CTL_STIE | CTL_WKUPIE | CTL_SPSIE | CTL_RSTIE | CTL_SOFIE | CTL_ESOFIE;
    USBD_CTL |= CTL_STIE | CTL_WKUPIE | CTL_SPSIE | CTL_RSTIE;

    nvic_irq_enable(USBD_LP_CAN0_RX0_IRQn, IRQ_PREEMPTION_PRIORITY, 0);

    reset_device();
    return 0;
}
int lusbd_hal_stop_device(unsigned int dev_idx)
{
    USBD_CTL = CTL_SETRST;
    USBD_INTF = 0U;
    USBD_CTL = CTL_SETRST | CTL_CLOSE;
    return 0;
}

int lusbd_hal_ep_open(unsigned int dev_idx, unsigned int dir, unsigned int ep_num, unsigned int type, unsigned int mps)
{
    if (0 == ep_num)
        return 0;

    if (LUSBD_IN_EP_MAX_NUM < ep_num)
        return -1;

    if (dir)
    {
        hal_ep_list[ep_num].tx_total_len = 0;
        hal_ep_list[ep_num].tx_remaining_len = 0;
        hal_ep_list[ep_num].tx_buf = NULL;
        hal_ep_list[ep_num].tx_mps = mps;
        USBD_EPxCS(ep_num) = EPxCS_RX_ST | get_gd32_ep_type(type) | ep_num;
        USBD_EP_TX_STAT_SET(ep_num, EPTX_NAK);
        USBD_TX_DTG_CLEAR(ep_num);
    }
    else
    {
        hal_ep_list[ep_num].rx_total_len = 0;
        hal_ep_list[ep_num].rx_remaining_len = 0;
        hal_ep_list[ep_num].rx_buf = NULL;
        hal_ep_list[ep_num].rx_mps = mps;
        USBD_EPxCS(ep_num) = EPxCS_TX_ST | get_gd32_ep_type(type) | ep_num;
        USBD_EP_RX_STAT_SET(ep_num, EPRX_NAK);
        USBD_RX_DTG_CLEAR(ep_num);
    }
    return 0;
}

int lusbd_hal_ep_set_halt(unsigned int dev_idx, unsigned int dir, unsigned int ep_num)
{
    if (LUSBD_IN_EP_MAX_NUM < ep_num)
        return -1;

    if (dir)
    {
        hal_ep_list[ep_num].tx_total_len = 0;
        hal_ep_list[ep_num].tx_remaining_len = 0;
        hal_ep_list[ep_num].tx_buf = NULL;
        USBD_EP_TX_STAT_SET(ep_num, EPTX_STALL);
    }
    else
    {
        hal_ep_list[ep_num].rx_total_len = 0;
        hal_ep_list[ep_num].rx_remaining_len = 0;
        hal_ep_list[ep_num].rx_buf = NULL;
        USBD_EP_RX_STAT_SET(ep_num, EPRX_STALL);
    }
    return 0;
}

int lusbd_hal_ep_clear_halt(unsigned int dev_idx, unsigned int dir, unsigned int ep_num)
{
    if (LUSBD_IN_EP_MAX_NUM < ep_num)
        return -1;

    if (dir)
    {
        USBD_TX_DTG_CLEAR(ep_num);
        if (EPTX_STALL == get_ep_status(dir, ep_num))
            USBD_EP_TX_STAT_SET(ep_num, EPTX_NAK);
    }
    else
    {
        USBD_RX_DTG_CLEAR(ep_num);
        if (EPRX_STALL == get_ep_status(dir, ep_num))
            USBD_EP_RX_STAT_SET(ep_num, EPRX_NAK);
    }
    return 0;
}

int lusbd_hal_ep_tx(unsigned int dev_idx, unsigned int ep_num, const void *buf, unsigned int len)
{
    unsigned int mps;

    if (0 == ep_num)
    {
        if (hal_ep_list[0].tx_mps < len)
            return -1;
        if (len)
            write_ep_ram(0, buf, len);
        ep_set_tx_count(0, len);
        USBD_EP_TX_STAT_SET(0, EPTX_VALID);
        return 0;
    }

    if (LUSBD_IN_EP_MAX_NUM < ep_num)
        return -1;

    hal_ep_list[ep_num].tx_buf = buf;
    hal_ep_list[ep_num].tx_remaining_len = len;
    hal_ep_list[ep_num].tx_total_len = len;
    mps = hal_ep_list[ep_num].tx_mps;
    if (mps <= len)
    {
        write_ep_ram(ep_num, buf, mps);
        ep_set_tx_count(ep_num, mps);
    }
    else
    {
        write_ep_ram(ep_num, buf, len);
        ep_set_tx_count(ep_num, len);
    }
    USBD_EP_TX_STAT_SET(ep_num, EPTX_VALID);
    return 0;
}

int lusbd_hal_ep_rx(unsigned int dev_idx, unsigned int ep_num, void *buf, unsigned int len)
{
    unsigned int mps;

    if (0 == ep_num)
    {
        if (hal_ep_list[0].rx_mps < len)
            return -1;
        hal_ep_list[0].rx_buf = buf;
        hal_ep_list[0].rx_total_len = len;
        ep_set_rx_count(0, len ? len : hal_ep_list[0].rx_mps);
        USBD_EP_RX_STAT_SET(0, EPRX_VALID);
        return 0;
    }

    if (LUSBD_OUT_EP_MAX_NUM < ep_num)
        return -1;

    hal_ep_list[ep_num].rx_buf = buf;
    hal_ep_list[ep_num].rx_remaining_len = len;
    hal_ep_list[ep_num].rx_total_len = len;
    mps = hal_ep_list[ep_num].rx_mps;
    if (mps <= len)
        ep_set_rx_count(ep_num, mps);
    else
        ep_set_rx_count(ep_num, len);
    USBD_EP_RX_STAT_SET(ep_num, EPRX_VALID);
    return 0;
}

int lusbd_hal_ep0_rx_setup(unsigned int dev_idx)
{
    ep_set_rx_count(0, hal_ep_list[0].rx_mps);
    USBD_EP_RX_STAT_SET(0, EPRX_VALID);
    return 0;
}

int lusbd_hal_set_address(unsigned int dev_idx, unsigned int addr)
{
    change_addr = addr;
    return 0;
}

int lusbd_hal_init_eps(unsigned int dev_idx, const lusbd_ep_t *out_ep_list, unsigned int out_ep_count, const lusbd_ep_t *in_ep_list, unsigned int in_ep_count)
{
    const lusbd_ep_t *ep;
    unsigned int buf_offset = 128 + 64;
    unsigned int buf_size;
    int i;

    for (i = 1; i < out_ep_count; i++)
    {
        ep = &out_ep_list[i];
        if (0 == ep->used)
            continue;

        if (62 < ep->max_alt_mps)
            buf_size = (ep->max_alt_mps + 31) & ~31;
        else
            buf_size = (ep->max_alt_mps + 3) & ~3;
        if (PACKET_BUFFER_MEMORY_SIZE < buf_offset + buf_size)
        {
            LUSBD_ERROR("Failed to init eps, required RAM exceeds the max(%u)", PACKET_BUFFER_MEMORY_SIZE);
            return -1;
        }
        EP_RX_ADDR(i) = buf_offset;
        lusbd_hal_ep_open(dev_idx, 0, i, ep->type, ep->max_packet_size);

        LUSBD_DEBUG("Set out ep(%u) RAM addr:%u size:%u", i, buf_offset, buf_size);
        buf_offset += buf_size;
    }
    for (i = 1; i < in_ep_count; i++)
    {
        ep = &in_ep_list[i];
        if (0 == ep->used)
            continue;

        buf_size = (ep->max_alt_mps + 3) & ~0x03;
        if (PACKET_BUFFER_MEMORY_SIZE < buf_offset + buf_size)
        {
            LUSBD_ERROR("Failed to init eps, required RAM exceeds the max(%u)", PACKET_BUFFER_MEMORY_SIZE);
            return -1;
        }
        EP_TX_ADDR(i) = buf_offset;
        lusbd_hal_ep_open(dev_idx, 1, i, ep->type, ep->max_packet_size);

        LUSBD_DEBUG("Set in ep(%u) RAM addr:%u size:%u", i, buf_offset, buf_size);
        buf_offset += buf_size;
    }
    return 0;
}

int lusbd_hal_set_remote_wakeup(unsigned int dev_idx, unsigned int enable)
{
    return -1;
}

int lusbd_hal_set_test_mode(unsigned int dev_idx, unsigned int test_mode)
{
    return -1;
}




static void transfer_handler(void)
{
    uint16_t int_flag;
    unsigned int ep_num;
    uint16_t ep_reg;
    unsigned int mps;
    unsigned int total_len;
    unsigned int remaining_len;
    uint8_t *rx_buf;
    unsigned int recv_len;


    while ((int_flag = USBD_INTF) & INTF_STIF)
    {
        ep_num = int_flag & INTF_EPNUM;
        if (LUSBD_IN_EP_MAX_NUM < ep_num)
            return;
        ep_reg = USBD_EPxCS(ep_num);

        if (ep_num)
        {
            if (ep_reg & EPxCS_RX_ST)
            {
                USBD_EP_RX_ST_CLEAR(ep_num);

                mps = hal_ep_list[ep_num].rx_mps;
                recv_len = ep_get_rx_count(ep_num);
                total_len = hal_ep_list[ep_num].rx_total_len;
                remaining_len = hal_ep_list[ep_num].rx_remaining_len;
                rx_buf = hal_ep_list[ep_num].rx_buf;

                if ((0 == total_len) || (NULL == rx_buf))
                {
                    hal_ep_list[ep_num].rx_total_len = 0;
                    hal_ep_list[ep_num].rx_remaining_len = 0;
                    hal_ep_list[ep_num].rx_buf = NULL;
                    lusbd_data_out_handler(0, ep_num, rx_buf, total_len);
                }
                else if (remaining_len < recv_len)
                {
                    hal_ep_list[ep_num].rx_total_len = 0;
                    hal_ep_list[ep_num].rx_remaining_len = 0;
                    hal_ep_list[ep_num].rx_buf = NULL;
                    read_ep_ram(ep_num, rx_buf + total_len - remaining_len, remaining_len);
                    lusbd_data_out_handler(0, ep_num, rx_buf, total_len);
                }
                else if ((mps > recv_len) || (remaining_len == recv_len))
                {
                    hal_ep_list[ep_num].rx_total_len = 0;
                    hal_ep_list[ep_num].rx_remaining_len = 0;
                    hal_ep_list[ep_num].rx_buf = NULL;
                    read_ep_ram(ep_num, rx_buf + total_len - remaining_len, recv_len);
                    lusbd_data_out_handler(0, ep_num, rx_buf, total_len - remaining_len + recv_len);
                }
                else
                {
                    read_ep_ram(ep_num, hal_ep_list[ep_num].rx_buf + total_len - remaining_len, mps);
                    hal_ep_list[ep_num].rx_remaining_len -= mps;
                    if (mps < hal_ep_list[ep_num].rx_remaining_len)
                        ep_set_rx_count(ep_num, mps);
                    else
                        ep_set_rx_count(ep_num, hal_ep_list[ep_num].rx_remaining_len);
                    USBD_EP_RX_STAT_SET(ep_num, EPRX_VALID);
                }
            }
            if (ep_reg & EPxCS_TX_ST)
            {
                USBD_EP_TX_ST_CLEAR(ep_num);

                mps = hal_ep_list[ep_num].tx_mps;
                total_len = hal_ep_list[ep_num].tx_total_len;
                remaining_len = hal_ep_list[ep_num].tx_remaining_len;

                if (mps < remaining_len)
                {
                    hal_ep_list[ep_num].tx_remaining_len -= mps;
                    remaining_len = hal_ep_list[ep_num].tx_remaining_len;
                    if (mps < remaining_len)
                    {
                        write_ep_ram(ep_num, (uint8_t *)hal_ep_list[ep_num].tx_buf + total_len - remaining_len, mps);
                        ep_set_tx_count(ep_num, mps);
                    }
                    else
                    {
                        write_ep_ram(ep_num, (uint8_t *)hal_ep_list[ep_num].tx_buf + total_len - remaining_len, remaining_len);
                        ep_set_tx_count(ep_num, remaining_len);
                    }
                    USBD_EP_TX_STAT_SET(ep_num, EPTX_VALID);
                }
                else
                {
                    hal_ep_list[ep_num].tx_total_len = 0;
                    hal_ep_list[ep_num].tx_remaining_len = 0;
                    hal_ep_list[ep_num].tx_buf = NULL;
                    lusbd_data_in_handler(0, ep_num);
                }
            }
        }
        else
        {
            if (ep_reg & EPxCS_RX_ST)  /* OUT */
            {
                USBD_EP_RX_ST_CLEAR(0);

                recv_len = ep_get_rx_count(0);
                if (ep_reg & EPxCS_SETUP)
                {
                    hal_ep_list[0].rx_total_len = 0;
                    hal_ep_list[0].rx_buf = NULL;
                    hal_ep_list[0].tx_total_len = 0;
                    change_addr = -1;
                    if (sizeof(usb_setup_data_t) != recv_len)
                    {
                        USBD_EP_TX_STAT_SET(0, EPTX_STALL);
                        USBD_EP_RX_STAT_SET(0, EPRX_STALL);
                        LUSBD_ERROR("gd32f30 setup packet len(%u) invalid, ep0 halted", recv_len);
                    }
                    else
                    {
                        USBD_EP_TX_STAT_SET(0, EPTX_NAK);
                        read_ep_ram(0, ep0_setup_buf, sizeof(usb_setup_data_t));
                        lusbd_setup_handler(0, ep0_setup_buf);
                    }
                }
                else
                {
                    total_len = hal_ep_list[0].rx_total_len;
                    rx_buf = hal_ep_list[0].rx_buf;
                    hal_ep_list[0].rx_total_len = 0;
                    hal_ep_list[0].rx_buf = NULL;
                    if ((0 == total_len) || (NULL == rx_buf))
                    {
                        lusbd_data_out_handler(0, 0, NULL, 0);
                    }
                    else if (total_len >= recv_len)
                    {
                        read_ep_ram(0, rx_buf, recv_len);
                        lusbd_data_out_handler(0, 0, rx_buf, recv_len);
                    }
                    else
                    {
                        read_ep_ram(0, rx_buf, total_len);
                        lusbd_data_out_handler(0, 0, rx_buf, total_len);
                    }
                }
            }
            else if (ep_reg & EPxCS_TX_ST)  /* IN */
            {
                USBD_EP_TX_ST_CLEAR(0);

                if (0 <= change_addr)
                {
                    USBD_DADDR = DADDR_USBEN | change_addr;
                    change_addr = -1;
                }
                lusbd_data_in_handler(0, 0);
            }
        }
    }
}

unsigned int cc_trans = 0;
unsigned int cc_wp = 0;
unsigned int cc_sp = 0;
unsigned int cc_rst = 0;
unsigned int cc_sof = 0;
unsigned int cc_esof = 0;
void USBD_LP_CAN0_RX0_IRQHandler(void)
{
    uint16_t int_flag;

    int_flag = USBD_INTF;

    if (int_flag & INTF_STIF)
    {
        cc_trans++;
        transfer_handler();
    }

    if (int_flag & INTF_WKUPIF)
    {
        cc_wp++;
        CLR(WKUPIF);
        lusbd_resume_handler(0);
    }

    if (int_flag & INTF_SPSIF)
    {
        cc_sp++;
        if (!(USBD_CTL & CTL_RSREQ))
        {
            /* clear of suspend interrupt flag bit must be done after setting of CTLR_SETSPS */
            CLR(SPSIF);
            lusbd_suspend_handler(0);
        }
    }

    if (int_flag & INTF_RSTIF)
    {
        CLR(RSTIF);
        cc_rst++;
        reset_device();
        lusbd_reset_handler(0, LUSBD_FULL_SPEED);
    }

    if (int_flag & INTF_SOFIF)
    {
        cc_sof++;
        CLR(SOFIF);
    }

    if (int_flag & INTF_ESOFIF)
    {
        cc_esof++;
        CLR(ESOFIF);
    }
}

void USBD_WKUP_IRQHandler(void)
{
    exti_interrupt_flag_clear(EXTI_18);
}
