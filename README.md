## Example 1
**FS Single CDC-ACM Port**

```c
#include "liteusbd_cdc_acm.h"

unsigned char rx_buf[CDCACM_RX_MPS_FS] __attribute__((aligned(4)));

void cdcacmd_rx_cb(unsigned int cdc_idx, const uint8_t *buf, unsigned int len)
{
    cdcacmd_recv(cdc_idx, rx_buf, CDCACM_RX_MPS_FS);
}
void cdcacmd_tx_cb(unsigned int cdc_idx)
{
}
cdcacmd_cb_t cdcacmd_cb =
{
    cdcacmd_rx_cb,
    cdcacmd_tx_cb,
    0,
    0
};

void user_cb(unsigned int dev_idx, unsigned int event)
{
    if (event == LUSBD_USER_EVENT_CONFIGURED)
        cdcacmd_recv(0, rx_buf, CDCACM_RX_MPS_FS);
}

void init(void)
{
    cdcacmd_add_class(0, 1, 0, 0, 0, &cdcacmd_cb);

    lusbd_set_user_cb(0, user_cb);
    lusbd_start_device(0);
}
```


## Example 2
**FS Dual CDC-ACM Ports with Loopback**

```c
/* Set LUSBD_CFG_DESC_LEN to 160 in liteusb_device_cfg.h */

#include "liteusbd_cdc_acm.h"

unsigned char mf_str[] __attribute__((aligned(4))) =
{
    8,
    USB_DESC_TYPE_STRING,
    'M', 0, 'F', 0, 'C', 0
};
int mf_str_idx = 0;

unsigned char rx_buf[2][CDCACM_RX_MPS_FS] __attribute__((aligned(4)));

void cdcacmd_rx_cb(unsigned int cdc_idx, const uint8_t *buf, unsigned int len)
{
    if (len && (0 == cdcacmd_send(cdc_idx, buf, len)))
        return;
    cdcacmd_recv(cdc_idx, rx_buf[cdc_idx], CDCACM_RX_MPS_FS);
}
void cdcacmd_tx_cb(unsigned int cdc_idx)
{
    cdcacmd_recv(cdc_idx, rx_buf[cdc_idx], CDCACM_RX_MPS_FS);
}
cdcacmd_cb_t cdcacmd_cb =
{
    cdcacmd_rx_cb,
    cdcacmd_tx_cb,
    0,
    0
};

void user_cb(unsigned int dev_idx, unsigned int event)
{
    if (event == LUSBD_USER_EVENT_CONFIGURED)
    {
        cdcacmd_recv(0, rx_buf[0], CDCACM_RX_MPS_FS);
        cdcacmd_recv(1, rx_buf[1], CDCACM_RX_MPS_FS);
    }
}

void init(void)
{
    cdcacmd_add_class(0, 1, 0, 0, 0, &cdcacmd_cb);
    cdcacmd_add_class(0, 1, 0, 0, 0, &cdcacmd_cb);

    mf_str_idx = lusbd_add_str(mf_str, sizeof(mf_str));
    lusbd_set_cfg_info(0, 1, 0, 0, 1, 500);
    lusbd_set_dev_info(0, 0x16c0, 0x05e1, 0x0001, mf_str_idx, 0, 0);
    lusbd_print_res_usage();

    lusbd_set_user_cb(0, user_cb);
    lusbd_start_device(0);
}
```
