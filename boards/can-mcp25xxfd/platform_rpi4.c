/*
 * Copyright (c) 2025, BlackBerry Limited. All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>

#include <sys/neutrino.h>
#include <sys/rpi_gpio.h>

#include <hw/libsockcan.h>
#include <sockcan_debug.h>

#include "platform.h"

extern int close(int fd);

/*
 * On the Raspberry Pi 4 the GPIOs belong to the rpi_gpio resource manager.
 *
 * GPIOs 0-27 share one interrupt, and rpi_gpio handles it. So the driver does
 * not touch the GPIO registers or the interrupt. It asks rpi_gpio to set up the
 * pin and to send an event when the pin goes low. When io-sock goes away, for
 * whatever reason, its connection closes and rpi_gpio turns the interrupt off.
 */
#define RPI_GPIO_PATH "/dev/gpio/msg"

static int GpioFd = -1;

static int rpi4_initialize(void) {
    int rc;

    if (GpioFd != -1) {
        // Already initialized.
        return EOK;
    }

    GpioFd = open(RPI_GPIO_PATH, O_RDWR | O_CLOEXEC);
    if (GpioFd == -1) {
        rc = errno;
        CAN_LOG_ERR("Unable to open %s. Is rpi_gpio running? Error=%s", RPI_GPIO_PATH, strerror(rc));
        return rc;
    }

    return EOK;
}

static void rpi4_deinitialize(void) {
    if (GpioFd != -1) {
        close(GpioFd);
        GpioFd = -1;
    }
}

// Send one command to rpi_gpio. A value it returns replaces *value.
static int rpi4_gpio_msg(uint16_t command, uint32_t gpio, unsigned *value) {
    rpi_gpio_msg_t msg = {
        .hdr.type = _IO_MSG,
        .hdr.mgrid = RPI_GPIO_IOMGR,
        .hdr.subtype = command,
        .gpio = gpio,
        .value = *value
    };

    if (MsgSend(GpioFd, &msg, sizeof(msg), &msg, sizeof(msg)) == -1) {
        return errno;
    }
    *value = msg.value;
    return EOK;
}

// Set what rpi_gpio watches the GPIO for, and the event it sends.
static int rpi4_gpio_watch(uint32_t gpio, unsigned detect, const struct sigevent *event) {
    rpi_gpio_event_t msg = {
        .hdr.type = _IO_MSG,
        .hdr.mgrid = RPI_GPIO_IOMGR,
        .hdr.subtype = RPI_GPIO_ADD_EVENT,
        .gpio = gpio,
        .detect = detect,
        .event = *event,
        .match = 1
    };

    return (MsgSend(GpioFd, &msg, sizeof(msg), NULL, 0) == -1) ? errno : EOK;
}

static int rpi4_setup_gpio(uint32_t gpio) {
    unsigned value;
    int rc;

    // Before I do anything, make sure the gpio I want is valid for this platform.
    if (gpio >= RPI_GPIO_NUM) {
        CAN_LOG_ERR("GPIO %d is out of range for RPI4. Must be between %d and %d.",
               gpio, 0, RPI_GPIO_NUM - 1);
        return EINVAL;
    }

    // A pulled-up input
    value = RPI_GPIO_FUNC_IN;
    if ((rc = rpi4_gpio_msg(RPI_GPIO_SET_SELECT, gpio, &value)) != EOK) {
        CAN_LOG_ERR("Unable to make GPIO %d an input. Error=%s", gpio, strerror(rc));
        return rc;
    }
    value = RPI_GPIO_PUD_UP;
    if ((rc = rpi4_gpio_msg(RPI_GPIO_PUD, gpio, &value)) != EOK) {
        CAN_LOG_ERR("Unable to turn on the pull-up of GPIO %d. Error=%s", gpio, strerror(rc));
        return rc;
    }

    return EOK;
}

static int rpi4_gpio_event_attach(uint32_t gpio, struct sigevent *event) {
    int rc;

    // rpi_gpio puts the GPIO number in the event's value.
    SIGEV_MAKE_UPDATEABLE(event);
    if (MsgRegisterEvent(event, GpioFd) == -1) {
        return errno;
    }

    // EBUSY means that another client already watches this GPIO.
    if ((rc = rpi4_gpio_watch(gpio, RPI_EVENT_EDGE_FALLING, event)) != EOK) {
        MsgUnregisterEvent(event);
    }
    return rc;
}

static void rpi4_gpio_event_detach(uint32_t gpio, struct sigevent *event) {
    rpi4_gpio_watch(gpio, RPI_EVENT_NONE, event);
    MsgUnregisterEvent(event);
}

// The MCP25xxFD holds the GPIO low for as long as it has something to report.
static int rpi4_gpio_irq_active(uint32_t gpio) {
    unsigned value = 0;

    return rpi4_gpio_msg(RPI_GPIO_READ, gpio, &value) == EOK && value == 0;
}

static void rpi4_gpio_irq_clear(uint32_t gpio) {
    // Nothing to do. rpi_gpio clears the interrupt before it sends the event.
}

const mcp25xxfd_platform_t Mcp25xxfdPlatformRpi4 = {
    .initialize = rpi4_initialize,
    .deinitialize = rpi4_deinitialize,
    .setup_gpio = rpi4_setup_gpio,
    .gpio_event_attach = rpi4_gpio_event_attach,
    .gpio_event_detach = rpi4_gpio_event_detach,
    .gpio_irq_active = rpi4_gpio_irq_active,
    .gpio_irq_clear = rpi4_gpio_irq_clear
};
