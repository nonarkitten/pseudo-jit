/*
 * am335x_regs.h -- the AM3358 (OSD335x) registers the Buffee bootloader uses.
 *
 * Register names, addresses and bit-field positions are those of Texas Instruments' AM335x Technical Reference Manual (SPRUH73): facts of the hardware.
 * Only the registers this code touches are listed, and only the bit fields it names; everything else in a register is anonymous padding.
 * A register NAME is a pointer to a union:  NAME->LONG (or ->BYTE) is the whole register, NAME->BIT.FIELD a field of it.
 *
 * Copyright (c) 2022-2026 the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#ifndef _AM335X_REGS_H
#define _AM335X_REGS_H

#include <stdint.h>

/* The registers are little-endian: a big-endian program (the PJIT payload built with BE=1) reads and writes them through these types in that order, bit fields
   included (GCC's scalar storage order; nothing in a little-endian one). */
#pragma scalar_storage_order little - endian

#define __READ const
#define __WRITE
#define __READ_WRITE

/* Where a register is: its physical address, unless the program that includes this maps the peripherals elsewhere (the PJIT payload: AM335X_VA = BUFFEE_IO). */
#ifndef AM335X_VA
#define AM335X_VA(pa) (pa)
#endif

/* one register: NAME->LONG (or ->BYTE) is the whole register; the _BIT forms add NAME->BIT.FIELD for the fields this code names (anonymous padding between
 * them) */
#define AM335X_REG32(NAME, ADDR, ACCESS)                                                                                                                       \
    typedef union {                                                                                                                                            \
        volatile uint32_t LONG;                                                                                                                                \
    } NAME##_t;                                                                                                                                                \
    static ACCESS NAME##_t *const NAME = (ACCESS NAME##_t *)AM335X_VA(ADDR)
#define AM335X_REG32_BIT(NAME, ADDR, ACCESS, FIELDS)                                                                                                           \
    typedef union {                                                                                                                                            \
        volatile uint32_t LONG;                                                                                                                                \
        volatile struct {                                                                                                                                      \
            FIELDS                                                                                                                                             \
        } BIT;                                                                                                                                                 \
    } NAME##_t;                                                                                                                                                \
    static ACCESS NAME##_t *const NAME = (ACCESS NAME##_t *)AM335X_VA(ADDR)
#define AM335X_REG32_TYPED(NAME, ADDR, ACCESS, BITS)                                                                                                           \
    typedef union {                                                                                                                                            \
        volatile uint32_t LONG;                                                                                                                                \
        volatile BITS BIT;                                                                                                                                     \
    } NAME##_t;                                                                                                                                                \
    static ACCESS NAME##_t *const NAME = (ACCESS NAME##_t *)AM335X_VA(ADDR)
#define AM335X_REG8(NAME, ADDR, ACCESS)                                                                                                                        \
    typedef union {                                                                                                                                            \
        volatile uint8_t BYTE;                                                                                                                                 \
    } NAME##_t;                                                                                                                                                \
    static ACCESS NAME##_t *const NAME = (ACCESS NAME##_t *)AM335X_VA(ADDR)
#define AM335X_REG8_BIT(NAME, ADDR, ACCESS, FIELDS)                                                                                                            \
    typedef union {                                                                                                                                            \
        volatile uint8_t BYTE;                                                                                                                                 \
        volatile struct {                                                                                                                                      \
            FIELDS                                                                                                                                             \
        } BIT;                                                                                                                                                 \
    } NAME##_t;                                                                                                                                                \
    static ACCESS NAME##_t *const NAME = (ACCESS NAME##_t *)AM335X_VA(ADDR)

/* a register whose bit-field type is named because the code keeps one in a variable */
typedef struct {
    uint32_t BASEADDRESS : 6;
    uint32_t CSVALID     : 1;
    uint32_t             : 1;
    uint32_t MASKADDRESS : 4;
    uint32_t             : 20;
} gpmc_config7_bits;

/* CM */
AM335X_REG32_BIT(CM_PER_L3S_CLKSTCTRL, 0x44E00004, __READ_WRITE, uint32_t CLKTRCTRL : 2; uint32_t : 1; uint32_t CLKACTIVITY_L3S_GCLK : 1; uint32_t : 28;);
AM335X_REG32_BIT(CM_PER_L3_CLKSTCTRL, 0x44E0000C, __READ_WRITE, uint32_t CLKTRCTRL : 2; uint32_t : 2; uint32_t CLKACTIVITY_L3_GCLK : 1; uint32_t : 27;);
AM335X_REG32_BIT(CM_PER_EMIF_CLKCTRL, 0x44E00028, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_PER_GPMC_CLKCTRL, 0x44E00030, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_PER_ELM_CLKCTRL, 0x44E00040, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_PER_SPI0_CLKCTRL, 0x44E0004C, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_PER_GPIO1_CLKCTRL, 0x44E000AC, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2;
    uint32_t OPTFCLKEN_GPIO_1_GDBCLK : 1; uint32_t : 13;);
AM335X_REG32_BIT(CM_PER_GPIO2_CLKCTRL, 0x44E000B0, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2;
    uint32_t OPTFCLKEN_GPIO_2_GDBCLK : 1; uint32_t : 13;);
AM335X_REG32_BIT(CM_PER_GPIO3_CLKCTRL, 0x44E000B4, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2;
    uint32_t OPTFCLKEN_GPIO_3_GDBCLK : 1; uint32_t : 13;);
AM335X_REG32_BIT(CM_PER_L3_INSTR_CLKCTRL, 0x44E000DC, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_PER_L3_CLKCTRL, 0x44E000E0, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_PER_PRU_ICSS_CLKCTRL, 0x44E000E8, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_PER_OCPWP_CLKCTRL, 0x44E00130, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_PER_PRU_ICSS_CLKSTCTRL, 0x44E00140, __READ_WRITE, uint32_t CLKTRCTRL : 2; uint32_t : 2; uint32_t CLKACTIVITY_PRUSS_OCP_GCLK : 1;
    uint32_t : 27;);
AM335X_REG32_BIT(CM_WKUP_CLKSTCTRL, 0x44E00400, __READ_WRITE, uint32_t CLKTRCTRL : 2; uint32_t CLKACTIVITY_L4_WKUP_GCLK : 1; uint32_t : 29;);
AM335X_REG32_BIT(CM_WKUP_CONTROL_CLKCTRL, 0x44E00404, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_WKUP_GPIO0_CLKCTRL, 0x44E00408, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2;
    uint32_t OPTFCLKEN_GPIO0_GDBCLK : 1; uint32_t : 13;);
AM335X_REG32_BIT(CM_WKUP_L4WKUP_CLKCTRL, 0x44E0040C, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_L3_AON_CLKSTCTRL, 0x44E00418, __READ_WRITE, uint32_t CLKTRCTRL : 2; uint32_t : 1; uint32_t CLKACTIVITY_L3_AON_GCLK : 1; uint32_t : 28;);
AM335X_REG32_BIT(CM_IDLEST_DPLL_MPU, 0x44E00420, __READ_WRITE, uint32_t ST_DPLL_CLK : 1; uint32_t : 7; uint32_t ST_MN_BYPASS : 1; uint32_t : 23;);
AM335X_REG32_BIT(CM_CLKSEL_DPLL_MPU, 0x44E0042C, __READ_WRITE, uint32_t DPLL_DIV : 7; uint32_t : 1; uint32_t DPLL_MULT : 11; uint32_t : 13;);
AM335X_REG32_BIT(CM_IDLEST_DPLL_DDR, 0x44E00434, __READ_WRITE, uint32_t ST_DPLL_CLK : 1; uint32_t : 7; uint32_t ST_MN_BYPASS : 1; uint32_t : 23;);
AM335X_REG32_BIT(CM_CLKSEL_DPLL_DDR, 0x44E00440, __READ_WRITE, uint32_t DPLL_DIV : 7; uint32_t : 1; uint32_t DPLL_MULT : 11; uint32_t : 13;);
AM335X_REG32_BIT(CM_IDLEST_DPLL_CORE, 0x44E0045C, __READ_WRITE, uint32_t ST_DPLL_CLK : 1; uint32_t : 7; uint32_t ST_MN_BYPASS : 1; uint32_t : 23;);
AM335X_REG32_BIT(CM_CLKSEL_DPLL_CORE, 0x44E00468, __READ_WRITE, uint32_t DPLL_DIV : 7; uint32_t : 1; uint32_t DPLL_MULT : 11; uint32_t : 13;);
AM335X_REG32_BIT(CM_IDLEST_DPLL_PER, 0x44E00470, __READ_WRITE, uint32_t ST_DPLL_CLK : 1; uint32_t : 7; uint32_t ST_MN_BYPASS : 1; uint32_t : 23;);
AM335X_REG32_BIT(CM_DIV_M4_DPLL_CORE, 0x44E00480, __READ_WRITE, uint32_t HSDIVIDER_CLKOUT1_DIV : 5; uint32_t : 27;);
AM335X_REG32_BIT(CM_DIV_M5_DPLL_CORE, 0x44E00484, __READ_WRITE, uint32_t HSDIVIDER_CLKOUT2_DIV : 5; uint32_t : 27;);
AM335X_REG32_BIT(CM_CLKMODE_DPLL_MPU, 0x44E00488, __READ_WRITE, uint32_t DPLL_EN : 3; uint32_t : 9; uint32_t DPLL_SSC_EN : 1; uint32_t : 19;);
AM335X_REG32_BIT(CM_CLKMODE_DPLL_PER, 0x44E0048C, __READ_WRITE, uint32_t DPLL_EN : 3; uint32_t : 9; uint32_t DPLL_SSC_EN : 1; uint32_t : 19;);
AM335X_REG32_BIT(CM_CLKMODE_DPLL_CORE, 0x44E00490, __READ_WRITE, uint32_t DPLL_EN : 3; uint32_t : 9; uint32_t DPLL_SSC_EN : 1; uint32_t : 19;);
AM335X_REG32_BIT(CM_CLKMODE_DPLL_DDR, 0x44E00494, __READ_WRITE, uint32_t DPLL_EN : 3; uint32_t : 9; uint32_t DPLL_SSC_EN : 1; uint32_t : 19;);
AM335X_REG32_BIT(CM_CLKSEL_DPLL_PERIPH, 0x44E0049C, __READ_WRITE, uint32_t DPLL_DIV : 8; uint32_t DPLL_MULT : 12; uint32_t : 4; uint32_t DPLL_SD_DIV : 8;);
AM335X_REG32_BIT(CM_DIV_M2_DPLL_MPU, 0x44E004A8, __READ_WRITE, uint32_t DPLL_CLKOUT_DIV : 5; uint32_t : 27;);
AM335X_REG32_BIT(CM_DIV_M2_DPLL_PER, 0x44E004AC, __READ_WRITE, uint32_t DPLL_CLKOUT_DIV : 7; uint32_t : 25;);
AM335X_REG32_BIT(CM_WKUP_UART0_CLKCTRL, 0x44E004B4, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_WKUP_I2C0_CLKCTRL, 0x44E004B8, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_WKUP_TIMER1_CLKCTRL, 0x44E004C4, __READ_WRITE, uint32_t MODULEMODE : 2; uint32_t : 14; uint32_t IDLEST : 2; uint32_t : 14;);
AM335X_REG32_BIT(CM_L4_WKUP_AON_CLKSTCTRL, 0x44E004CC, __READ_WRITE, uint32_t : 2; uint32_t CLKACTIVITY_L4_WKUP_AON_GCLK : 1; uint32_t : 29;);
AM335X_REG32_BIT(CM_DIV_M6_DPLL_CORE, 0x44E004D8, __READ_WRITE, uint32_t HSDIVIDER_CLKOUT3_DIV : 5; uint32_t : 27;);

/* RM */
AM335X_REG32(RM_PER_RSTCTRL, 0x44E00C00, __READ_WRITE);

/* PRM */
AM335X_REG32_BIT(PRM_RSTCTRL, 0x44E00F00, __READ_WRITE, uint32_t : 1; uint32_t RST_GLOBAL_COLD_SW : 1; uint32_t : 30;);

/* GPIO */
AM335X_REG32_BIT(GPIO0_SYSCONFIG, 0x44E07010, __READ_WRITE, uint32_t : 3; uint32_t IDLEMODE : 2; uint32_t : 27;);
AM335X_REG32_BIT(GPIO0_CTRL, 0x44E07130, __READ_WRITE, uint32_t DISABLEMODULE : 1; uint32_t : 31;);
AM335X_REG32_BIT(GPIO0_OE, 0x44E07134, __READ_WRITE, uint32_t : 13; uint32_t OUTPUTEN13 : 1; uint32_t : 18;);
AM335X_REG32_BIT(GPIO0_DATAOUT, 0x44E0713C, __READ_WRITE, uint32_t : 13; uint32_t DATAOUT13 : 1; uint32_t : 18;);
AM335X_REG32(GPIO0_SETDATAOUT, 0x44E07194, __READ_WRITE);
AM335X_REG32_BIT(GPIO1_SYSCONFIG, 0x4804C010, __READ_WRITE, uint32_t : 3; uint32_t IDLEMODE : 2; uint32_t : 27;);
AM335X_REG32_BIT(GPIO1_CTRL, 0x4804C130, __READ_WRITE, uint32_t DISABLEMODULE : 1; uint32_t : 31;);
AM335X_REG32_BIT(GPIO2_SYSCONFIG, 0x481AC010, __READ_WRITE, uint32_t : 3; uint32_t IDLEMODE : 2; uint32_t : 27;);
AM335X_REG32_BIT(GPIO2_CTRL, 0x481AC130, __READ_WRITE, uint32_t DISABLEMODULE : 1; uint32_t : 31;);
AM335X_REG32_BIT(GPIO2_OE, 0x481AC134, __READ_WRITE, uint32_t : 6; uint32_t OUTPUTEN6 : 1; uint32_t OUTPUTEN7 : 1; uint32_t OUTPUTEN8 : 1; uint32_t : 23;);
AM335X_REG32_BIT(GPIO2_DATAIN, 0x481AC138, __READ, uint32_t : 6; uint32_t DATAIN6 : 1; uint32_t DATAIN7 : 1; uint32_t DATAIN8 : 1; uint32_t : 23;);
AM335X_REG32_BIT(GPIO3_SYSCONFIG, 0x481AE010, __READ_WRITE, uint32_t : 3; uint32_t IDLEMODE : 2; uint32_t : 27;);
AM335X_REG32_BIT(GPIO3_CTRL, 0x481AE130, __READ_WRITE, uint32_t DISABLEMODULE : 1; uint32_t : 31;);
AM335X_REG32_BIT(GPIO3_OE, 0x481AE134, __READ_WRITE, uint32_t : 16; uint32_t OUTPUTEN16 : 1; uint32_t : 15;);
AM335X_REG32_BIT(GPIO3_DATAOUT, 0x481AE13C, __READ_WRITE, uint32_t : 16; uint32_t DATAOUT16 : 1; uint32_t : 15;);

/* UART */
AM335X_REG8(UART0_DLL, 0x44E09000, __READ_WRITE);
AM335X_REG8(UART0_IER, 0x44E09004, __READ_WRITE);
AM335X_REG8(UART0_IIR, 0x44E09008, __READ_WRITE);
AM335X_REG8(UART0_LCR, 0x44E0900C, __READ_WRITE);
AM335X_REG8(UART0_MCR, 0x44E09010, __READ_WRITE);
AM335X_REG8_BIT(UART0_LSR, 0x44E09014, __READ_WRITE, uint8_t RX_FIFO_E : 1; uint8_t : 7;);
AM335X_REG8(UART0_MDR1, 0x44E09020, __READ_WRITE);
AM335X_REG8_BIT(UART0_SSR, 0x44E09044, __READ_WRITE, uint8_t TX_FIFO_FULL : 1; uint8_t : 7;);
AM335X_REG8_BIT(UART0_SYSC, 0x44E09054, __READ_WRITE, uint8_t : 1; uint8_t SOFTRESET : 1; uint8_t : 6;);
AM335X_REG8_BIT(UART0_SYSS, 0x44E09058, __READ, uint8_t RESETDONE : 1; uint8_t : 7;);

/* I2C */
AM335X_REG32_BIT(I2C0_SYSC, 0x44E0B010, __READ_WRITE, uint32_t AUTOIDLE : 1; uint32_t SRST : 1; uint32_t : 30;);
AM335X_REG32_BIT(I2C0_IRQSTATUS_RAW, 0x44E0B024, __READ_WRITE, uint32_t AL : 1; uint32_t NACK : 1; uint32_t ARDY : 1; uint32_t RRDY : 1; uint32_t XRDY : 1;
    uint32_t : 3; uint32_t BF : 1; uint32_t : 3; uint32_t BB : 1; uint32_t : 19;);
AM335X_REG32_BIT(I2C0_IRQSTATUS, 0x44E0B028, __READ_WRITE, uint32_t : 2; uint32_t ARDY : 1; uint32_t RRDY : 1; uint32_t XRDY : 1; uint32_t : 27;);
AM335X_REG32(I2C0_IRQENABLE_CLR, 0x44E0B030, __READ_WRITE);
AM335X_REG32_BIT(I2C0_BUF, 0x44E0B094, __READ_WRITE, uint32_t : 6; uint32_t TXFIFO_CLR : 1; uint32_t : 7; uint32_t RXFIFO_CLR : 1; uint32_t : 17;);
AM335X_REG32_BIT(I2C0_CNT, 0x44E0B098, __READ_WRITE, uint32_t DCOUNT : 16; uint32_t : 16;);
AM335X_REG32_BIT(I2C0_DATA, 0x44E0B09C, __READ_WRITE, uint32_t DATA : 8; uint32_t : 24;);
AM335X_REG32_BIT(I2C0_CON, 0x44E0B0A4, __READ_WRITE, uint32_t : 15; uint32_t I2C_EN : 1; uint32_t : 16;);
AM335X_REG32_BIT(I2C0_OA, 0x44E0B0A8, __READ_WRITE, uint32_t OA : 10; uint32_t : 22;);
AM335X_REG32_BIT(I2C0_SA, 0x44E0B0AC, __READ_WRITE, uint32_t SA : 10; uint32_t : 22;);
AM335X_REG32(I2C0_PSC, 0x44E0B0B0, __READ_WRITE);
AM335X_REG32(I2C0_SCLL, 0x44E0B0B4, __READ_WRITE);
AM335X_REG32(I2C0_SCLH, 0x44E0B0B8, __READ_WRITE);

/* OTHER */
AM335X_REG32_BIT(INIT_PRIORITY_0, 0x44E10608, __READ_WRITE, uint32_t HOST_ARM : 2; uint32_t : 30;);
AM335X_REG32(DDR_IO_CTRL, 0x44E10E04, __READ_WRITE);
AM335X_REG32_BIT(VTP_CTRL, 0x44E10E0C, __READ_WRITE, uint32_t CLRZ : 1; uint32_t FILTER : 3; uint32_t : 1; uint32_t READY : 1; uint32_t ENABLE : 1;
    uint32_t : 25;);
AM335X_REG32(DDR_CKE_CTRL, 0x44E1131C, __READ_WRITE);
AM335X_REG32(DDR_CMD0_IOCTRL, 0x44E11404, __READ_WRITE);
AM335X_REG32(DDR_CMD1_IOCTRL, 0x44E11408, __READ_WRITE);
AM335X_REG32(DDR_CMD2_IOCTRL, 0x44E1140C, __READ_WRITE);
AM335X_REG32(DDR_DATA0_IOCTRL, 0x44E11440, __READ_WRITE);
AM335X_REG32(DDR_DATA1_IOCTRL, 0x44E11444, __READ_WRITE);
AM335X_REG32_BIT(EMIF_STATUS, 0x4C000004, __READ, uint32_t : 2; uint32_t REG_PHY_DLL_READY : 1; uint32_t : 29;);
AM335X_REG32(EMIF_SDRAM_CONFIG, 0x4C000008, __READ_WRITE);
AM335X_REG32(EMIF_SDRAM_REF_CTRL, 0x4C000010, __READ_WRITE);
AM335X_REG32(EMIF_SDRAM_REF_CTRL_SHDW, 0x4C000014, __READ_WRITE);
AM335X_REG32(EMIF_SDRAM_TIM_1, 0x4C000018, __READ_WRITE);
AM335X_REG32(EMIF_SDRAM_TIM_1_SHDW, 0x4C00001C, __READ_WRITE);
AM335X_REG32(EMIF_SDRAM_TIM_2, 0x4C000020, __READ_WRITE);
AM335X_REG32(EMIF_SDRAM_TIM_2_SHDW, 0x4C000024, __READ_WRITE);
AM335X_REG32(EMIF_SDRAM_TIM_3, 0x4C000028, __READ_WRITE);
AM335X_REG32(EMIF_SDRAM_TIM_3_SHDW, 0x4C00002C, __READ_WRITE);
AM335X_REG32(EMIF_ZQ_CONFIG, 0x4C0000C8, __READ_WRITE);
AM335X_REG32(EMIF_DDR_PHY_CTRL_1, 0x4C0000E4, __READ_WRITE);
AM335X_REG32(EMIF_DDR_PHY_CTRL_1_SHDW, 0x4C0000E8, __READ_WRITE);
AM335X_REG32(EMIF_DDR_PHY_CTRL_2, 0x4C0000EC, __READ_WRITE);

/* CONF */
AM335X_REG32_BIT(CONF_SPI0_SCLK, 0x44E10950, __READ_WRITE, uint32_t MMODE : 3; uint32_t : 2; uint32_t RXACTIVE : 1; uint32_t : 26;);
AM335X_REG32_BIT(CONF_SPI0_D0, 0x44E10954, __READ_WRITE, uint32_t MMODE : 3; uint32_t : 1; uint32_t PUTYPESEL : 1; uint32_t RXACTIVE : 1; uint32_t : 26;);
AM335X_REG32_BIT(CONF_SPI0_D1, 0x44E10958, __READ_WRITE, uint32_t MMODE : 3; uint32_t : 1; uint32_t PUTYPESEL : 1; uint32_t RXACTIVE : 1; uint32_t : 26;);
AM335X_REG32_BIT(CONF_SPI0_CS0, 0x44E1095C, __READ_WRITE, uint32_t MMODE : 3; uint32_t : 2; uint32_t RXACTIVE : 1; uint32_t : 26;);
AM335X_REG32_BIT(CONF_ECAP0_IN_PWM0_OUT, 0x44E10964, __READ_WRITE, uint32_t MMODE : 3; uint32_t PUDEN : 1; uint32_t : 28;);
AM335X_REG32(CONF_UART0_RXD, 0x44E10970, __READ_WRITE);
AM335X_REG32(CONF_UART0_TXD, 0x44E10974, __READ_WRITE);

/* CMD */
AM335X_REG32(CMD0_REG_PHY_CTRL_SLAVE_RATIO_0, 0x44E1201C, __READ_WRITE);
AM335X_REG32(CMD0_REG_PHY_INVERT_CLKOUT_0, 0x44E1202C, __READ_WRITE);
AM335X_REG32(CMD1_REG_PHY_CTRL_SLAVE_RATIO_0, 0x44E12050, __READ_WRITE);
AM335X_REG32(CMD1_REG_PHY_INVERT_CLKOUT_0, 0x44E12060, __READ_WRITE);
AM335X_REG32(CMD2_REG_PHY_CTRL_SLAVE_RATIO_0, 0x44E12084, __READ_WRITE);
AM335X_REG32(CMD2_REG_PHY_INVERT_CLKOUT_0, 0x44E12094, __READ_WRITE);

/* DATA */
AM335X_REG32(DATA0_REG_PHY_RD_DQS_SLAVE_RATIO_0, 0x44E120C8, __READ_WRITE);
AM335X_REG32(DATA0_REG_PHY_WR_DQS_SLAVE_RATIO_0, 0x44E120DC, __READ_WRITE);
AM335X_REG32(DATA0_REG_PHY_FIFO_WE_SLAVE_RATIO_0, 0x44E12108, __READ_WRITE);
AM335X_REG32(DATA0_REG_PHY_WR_DATA_SLAVE_RATIO_0, 0x44E12120, __READ_WRITE);
AM335X_REG32(DATA0_REG_PHY_USE_RANK0_DELAYS, 0x44E12134, __READ_WRITE);
AM335X_REG32(DATA1_REG_PHY_RD_DQS_SLAVE_RATIO_0, 0x44E1216C, __READ_WRITE);
AM335X_REG32(DATA1_REG_PHY_WR_DQS_SLAVE_RATIO_0, 0x44E12180, __READ_WRITE);
AM335X_REG32(DATA1_REG_PHY_FIFO_WE_SLAVE_RATIO_0, 0x44E121AC, __READ_WRITE);
AM335X_REG32(DATA1_REG_PHY_WR_DATA_SLAVE_RATIO_0, 0x44E121C4, __READ_WRITE);
AM335X_REG32(DATA1_REG_PHY_USE_RANK0_DELAYS, 0x44E121D8, __READ_WRITE);

/* DMTIMER */
AM335X_REG32_BIT(DMTIMER1_1MS_TIOCP_CFG, 0x44E31010, __READ_WRITE, uint32_t : 1; uint32_t SOFTRESET : 1; uint32_t : 30;);
AM335X_REG32_BIT(DMTIMER1_1MS_TISTAT, 0x44E31014, __READ, uint32_t RESETDONE : 1; uint32_t : 31;);
AM335X_REG32_BIT(DMTIMER1_1MS_TCLR, 0x44E31024, __READ_WRITE, uint32_t ST : 1; uint32_t AR : 1; uint32_t : 30;);
AM335X_REG32(DMTIMER1_1MS_TCRR, 0x44E31028, __READ_WRITE);
AM335X_REG32(DMTIMER1_1MS_TLDR, 0x44E3102C, __READ_WRITE);
AM335X_REG32(DMTIMER1_1MS_TTGR, 0x44E31030, __READ_WRITE);

/* MCSPI */
AM335X_REG32_BIT(MCSPI0_SYSCONFIG, 0x48030110, __READ_WRITE, uint32_t : 1; uint32_t SOFTRESET : 1; uint32_t : 1; uint32_t SIDLEMODE : 2; uint32_t : 3;
    uint32_t CLOCKACTIVITY : 2; uint32_t : 22;);
AM335X_REG32_BIT(MCSPI0_SYSSTATUS, 0x48030114, __READ, uint32_t RESETDONE : 1; uint32_t : 31;);
AM335X_REG32(MCSPI0_MODULCTRL, 0x48030128, __READ_WRITE);
AM335X_REG32_BIT(MCSPI0_CH0CONF, 0x4803012C, __READ_WRITE, uint32_t : 20; uint32_t FORCE : 1; uint32_t : 11;);
AM335X_REG32_BIT(MCSPI0_CH0STAT, 0x48030130, __READ, uint32_t RXS : 1; uint32_t TXS : 1; uint32_t : 30;);
AM335X_REG32_BIT(MCSPI0_CH0CTRL, 0x48030134, __READ_WRITE, uint32_t EN : 1; uint32_t : 7; uint32_t EXTCLK : 8; uint32_t : 16;);
AM335X_REG32(MCSPI0_TX0, 0x48030138, __READ_WRITE);
AM335X_REG32(MCSPI0_RX0, 0x4803013C, __READ);
AM335X_REG32(MCSPI0_XFERLEVEL, 0x4803017C, __READ_WRITE);

/* INTC */
AM335X_REG32(INTC_SYSCONFIG, 0x48200010, __READ_WRITE);
AM335X_REG32(INTC_SYSSTATUS, 0x48200014, __READ);
AM335X_REG32(INTC_SIR_IRQ, 0x48200040, __READ);
AM335X_REG32(INTC_CONTROL, 0x48200048, __WRITE);
AM335X_REG32(INTC_THRESHOLD, 0x48200068, __READ_WRITE);

/* PRU */
AM335X_REG32_BIT(PRU0_CTRL, 0x4A322000, __READ_WRITE, uint32_t : 1; uint32_t ENABLE : 1; uint32_t : 30;);
AM335X_REG32_BIT(PRU1_CTRL, 0x4A324000, __READ_WRITE, uint32_t : 1; uint32_t ENABLE : 1; uint32_t : 30;);

/* GPMC */
AM335X_REG32_BIT(GPMC_SYSCONFIG, 0x50000010, __READ_WRITE, uint32_t : 1; uint32_t SOFTRESET : 1; uint32_t : 1; uint32_t SIDLEMODE : 2; uint32_t : 27;);
AM335X_REG32_BIT(GPMC_SYSSTATUS, 0x50000014, __READ, uint32_t RESETDONE : 1; uint32_t : 31;);
AM335X_REG32(GPMC_IRQENABLE, 0x5000001C, __READ_WRITE);
AM335X_REG32(GPMC_TIMEOUT_CONTROL, 0x50000040, __READ_WRITE);
AM335X_REG32_BIT(GPMC_ERR_TYPE, 0x50000048, __READ_WRITE, uint32_t : 2; uint32_t ERRORTIMEOUT : 1; uint32_t : 29;);
AM335X_REG32_BIT(GPMC_CONFIG, 0x50000050, __READ_WRITE, uint32_t : 8; uint32_t WAIT0PINPOLARITY : 1; uint32_t : 23;);
AM335X_REG32_TYPED(GPMC_CONFIG7_0, 0x50000078, __READ_WRITE, gpmc_config7_bits);
AM335X_REG32(GPMC_CONFIG1_2, 0x500000C0, __READ_WRITE);
AM335X_REG32(GPMC_CONFIG2_2, 0x500000C4, __READ_WRITE);
AM335X_REG32(GPMC_CONFIG3_2, 0x500000C8, __READ_WRITE);
AM335X_REG32(GPMC_CONFIG4_2, 0x500000CC, __READ_WRITE);
AM335X_REG32(GPMC_CONFIG5_2, 0x500000D0, __READ_WRITE);
AM335X_REG32(GPMC_CONFIG6_2, 0x500000D4, __READ_WRITE);
AM335X_REG32_TYPED(GPMC_CONFIG7_2, 0x500000D8, __READ_WRITE, gpmc_config7_bits);

/* aliases and constants */
#define UART0_DLH    UART0_IER
#define UART0_RHR    UART0_DLL
#define UART0_THR    UART0_DLL
#define I2C_IRQ_AL   (0x1UL << 0)
#define I2C_IRQ_ARDY (0x1UL << 2)
#define I2C_IRQ_NACK (0x1UL << 1)

#pragma scalar_storage_order default

#endif
