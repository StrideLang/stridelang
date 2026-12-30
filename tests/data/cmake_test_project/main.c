#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "dsp.h"

static int failures = 0;

static void expect(bool ok, const char *what, int32_t status) {
    if (!ok) {
        printf("FAILED: %s (status %d: %s)\n", what, (int)status,
               stride_host_status_message(status));
        ++failures;
    }
}

int main(void) {
    const double rawSensorValue = 10.0;
    const double alertThreshold = 2.0;
    double filteredValue = -1.0;
    bool alertTriggered = true;

    int32_t status = SensorDSP_process(&rawSensorValue, &alertThreshold,
                                       &filteredValue, &alertTriggered);
    expect(status == STRIDE_HOST_NOT_INITIALIZED, "process before init", status);
    expect(filteredValue == -1.0, "nothing is written before init", status);

    /* Twice: _init starts again from the defaults, the filter's memory too */
    for (int run = 0; run < 2; ++run) {
        status = SensorDSP_init();
        expect(status == 0, "init", status);

        /* 0.15 * 10 */
        status = SensorDSP_process(&rawSensorValue, &alertThreshold,
                                   &filteredValue, &alertTriggered);
        printf("Filtered: %f, Alert: %d\n", filteredValue, (int)alertTriggered);
        expect(status == 0, "process", status);
        expect(fabs(filteredValue - 1.5) < 1e-9, "first value is 1.5", status);
        expect(!alertTriggered, "1.5 is below the threshold", status);

        /* 0.15 * 10 + 0.85 * 1.5 */
        status = SensorDSP_process(&rawSensorValue, &alertThreshold,
                                   &filteredValue, &alertTriggered);
        printf("Filtered: %f, Alert: %d\n", filteredValue, (int)alertTriggered);
        expect(fabs(filteredValue - 2.775) < 1e-9, "second value is 2.775",
               status);
        expect(alertTriggered, "2.775 is above the threshold", status);
    }

    /* The inputs are the caller's: nothing writes to them */
    expect(rawSensorValue == 10.0 && alertThreshold == 2.0,
           "the inputs are unchanged", status);

    status = SensorDSP_process(&rawSensorValue, NULL, &filteredValue,
                               &alertTriggered);
    expect(status == STRIDE_HOST_NULL_ARGUMENT, "a NULL argument", status);
    return failures;
}
