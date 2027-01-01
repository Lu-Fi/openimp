#include "t41_rate_control.h"

#include <limits.h>
#include <string.h>

static uint32_t openimp_t41_rate_control_read_u32(const uint8_t *base,
                                                  size_t offset)
{
    uint32_t value;

    memcpy(&value, base + offset, sizeof(value));
    return value;
}

int openimp_t41_rate_control_extract_feedback(
    const void *slice_status, size_t slice_status_size,
    uint32_t completed_bits, OpenIMPT41RateControlFeedback *feedback)
{
    const uint8_t *status = (const uint8_t *)slice_status;
    uint32_t block_count;
    uint32_t bit_denominator;

    if (!status || !feedback ||
        slice_status_size < OPENIMP_T41_RATE_CONTROL_INPUT_SIZE)
        return -1;

    /* Exact OEM oOIo normalization:
     *   count = status[0x24] + 4 * status[0x28]
     *         + 16 * status[0x2c] + 64 * status[0x30]
     * A main-channel frame reports 32640 here (240 by 136 8x8 blocks),
     * while the 640x360 channel reports 3680 (80 by 46 padded blocks). */
    block_count = openimp_t41_rate_control_read_u32(status, 0x24u);
    block_count += openimp_t41_rate_control_read_u32(status, 0x28u) << 2;
    block_count += openimp_t41_rate_control_read_u32(status, 0x2cu) << 4;
    block_count += openimp_t41_rate_control_read_u32(status, 0x30u) << 6;
    if (block_count == 0u)
        block_count = 1u;
    bit_denominator = completed_bits != 0u ? completed_bits : 1u;

    feedback->block_count = block_count;
    feedback->field_20_percent =
        openimp_t41_rate_control_read_u32(status, 0x20u) * 100u /
        block_count;
    feedback->field_1c_percent =
        openimp_t41_rate_control_read_u32(status, 0x1cu) * 100u /
        block_count;
    feedback->field_14_bit_percent =
        openimp_t41_rate_control_read_u32(status, 0x14u) * 100u /
        bit_denominator;
    feedback->field_18_quarters_per_block =
        openimp_t41_rate_control_read_u32(status, 0x18u) * 25u /
        block_count;
    return 0;
}

/* Beyond vendor (#2712): a CBR channel that is over its rate even at the
 * maximum QP runs the measured clock ahead of the target clock without a
 * limit (lI1i 0x102c4c just reads it), and stays at the maximum QP for
 * minutes after the scene is easy again.  With controller->bound_debt the
 * debt is kept at the size of the history (words[0], 3 s of the rate). */
static void openimp_t41_rate_control_bound_debt(
    OpenIMPT41RateControlWindow *window)
{
    uint32_t *w = window->words;
    uint64_t limit = (uint64_t)w[0] * 90000u / w[4];

    if (((const uint8_t *)&w[5])[0] == 0u || w[0] == 0u || w[6] <= w[8] ||
        w[6] - w[8] <= limit)
        return;
    w[6] = w[8] + (uint32_t)limit;
    w[7] = 0u;
}

int openimp_t41_rate_control_window_update(
    OpenIMPT41RateControlWindow *window, uint32_t completed_bits)
{
    OpenIMPT41RateControlWindow next;
    uint64_t product;
    uint32_t accumulator_18;
    uint32_t accumulator_20;
    uint32_t remainder_1c;
    uint32_t remainder_24;
    uint32_t reduction_units = 0u;
    uint32_t threshold;
    uint32_t value;

    if (!window || window->words[3] == 0u || window->words[4] == 0u)
        return -1;
    next = *window;

    accumulator_18 = next.words[6];
    accumulator_20 = next.words[8];
    threshold = next.words[1];
    if ((((const uint8_t *)&next.words[5])[0]) == 0u) {
        value = accumulator_20 - threshold;
        if (accumulator_18 < value) {
            next.words[15] += value - accumulator_18;
            accumulator_18 = value;
        }
    }

    product = (uint64_t)completed_bits * 90000u;
    value = next.words[7] + (uint32_t)(product % next.words[4]);
    remainder_1c = value % next.words[4];
    accumulator_18 += value / next.words[4] +
                      (uint32_t)(product / next.words[4]);

    product = (uint64_t)next.words[2] * 90000u;
    value = next.words[9] + (uint32_t)(product % next.words[3]);
    remainder_24 = value % next.words[3];
    accumulator_20 += value / next.words[3] +
                      (uint32_t)(product / next.words[3]);

    if (threshold < accumulator_20 && threshold < accumulator_18) {
        uint32_t lower = accumulator_20 < accumulator_18
            ? accumulator_20 : accumulator_18;

        reduction_units = (lower - threshold) / 90000u;
        value = reduction_units * 90000u;
        accumulator_18 -= value;
        accumulator_20 -= value;
    }

    next.words[10] += reduction_units;
    next.words[6] = accumulator_18;
    next.words[8] = accumulator_20;
    ++next.words[14];
    value = next.words[12] + completed_bits;
    next.words[13] += value < next.words[12];
    next.words[12] = value;

    /* With flag +0x15 clear, OEM keeps the later of the two fractional
     * accumulators.  The cross-product preserves its exact tie-break without
     * introducing floating-point arithmetic. */
    if (((const uint8_t *)&next.words[5])[1] == 0u &&
        (accumulator_20 < accumulator_18 ||
         (accumulator_20 == accumulator_18 &&
          (uint64_t)next.words[4] * remainder_24 <
              (uint64_t)remainder_1c * next.words[3]))) {
        next.words[8] = accumulator_18;
        next.words[9] = remainder_1c;
    } else {
        next.words[7] = remainder_1c;
        next.words[9] = remainder_24;
    }

    *window = next;
    return 0;
}

/* OEM oOlo (0x10261c), asked before the update: -1 = the picture overdraws
 * the history, 0 = it fits, > 0 = bytes of filler that keep a CBR history
 * from growing past its size (words[0]). */
static int32_t openimp_t41_rate_control_filler(
    const OpenIMPT41RateControlWindow *window, uint32_t completed_bits)
{
    const uint32_t *w = window->words;
    const uint8_t *flags = (const uint8_t *)&w[5];
    uint64_t product;
    uint64_t rest;
    uint64_t level;
    uint32_t used = w[6];
    uint32_t used_rest;
    uint32_t clock = w[8];

    if (flags[0] == 0u && used < clock - w[1])
        used = clock - w[1];
    product = (uint64_t)completed_bits * 90000u;
    rest = (uint64_t)w[7] + product % w[4];
    used += (uint32_t)(rest / w[4]) + (uint32_t)(product / w[4]);
    used_rest = (uint32_t)(rest % w[4]);
    if (clock < used ||
        (clock == used &&
         (uint64_t)w[4] * w[9] < (uint64_t)used_rest * w[3]))
        return -1;
    if (flags[0] == 0u)
        return 0;

    product = (uint64_t)w[2] * 90000u;
    rest = w[9] + product % w[3];
    clock += (uint32_t)(rest / w[3]) + (uint32_t)(product / w[3]);
    level = (uint64_t)(clock - used) * w[4] / 90000u;
    level += (uint64_t)(int64_t)(
        ((int32_t)(rest % w[3] * w[4] / w[3]) - (int32_t)used_rest) / 90000);
    return level > w[0] ? (int32_t)((level - w[0] + 7u) / 8u) : 0;
}

/* The filler as the request carries it (UpdateRateCtrl: at least 8 bytes) */
static uint32_t openimp_t41_rate_control_filler_bits(int32_t filler)
{
    if (filler <= 0)
        return 0u;
    return (filler < 8 ? 8u : (uint32_t)filler) * 8u;
}

/* QP step of a picture that needs filler (o1II 0x105240): two down, except
 * for a static picture at or below the start QP with SC_PREVENTION */
static int32_t openimp_t41_rate_control_filler_step(int steer, int32_t qp,
                                                    int32_t start_qp)
{
    return steer && qp <= start_qp ? 0 : -2;
}

static int32_t openimp_t41_divide_signed(int32_t numerator,
                                         int32_t denominator)
{
    /* C99 division truncates toward zero, as does the OEM MIPS `div`. */
    return numerator / denominator;
}

/* Beyond vendor (#2427): the OEM level is a 32-bit value.  A channel that
 * cannot keep its rate at the maximum QP overdraws the history without a
 * limit, the level wraps to a large credit and the QP falls to the minimum.
 * Hold it well inside the range (3 * level is formed later). */
#define OPENIMP_T41_RC_LEVEL_MAX (INT32_MAX / 3)

int32_t openimp_t41_rate_control_window_target(
    const OpenIMPT41RateControlWindow *window)
{
    uint64_t product;
    uint32_t measured_time;
    uint32_t target_time;
    uint32_t measured_fraction;
    uint32_t target_fraction;

    if (!window || window->words[3] == 0u)
        return 0;

    measured_time = window->words[6];
    measured_fraction = window->words[7];
    target_time = window->words[8];
    product = (uint64_t)window->words[4] * window->words[9];
    target_fraction = (uint32_t)(product / window->words[3]);

    /* Exact OEM lI1i recovery.  When the low byte at +0x14 is clear the
     * controller first catches the measured clock up to its latency floor. */
    if (((const uint8_t *)&window->words[5])[0] == 0u) {
        uint32_t floor = target_time - window->words[1];

        if (measured_time < floor) {
            measured_time = floor;
            measured_fraction = target_fraction;
        }
    }

    if (target_time >= measured_time &&
        (target_time != measured_time ||
         (uint64_t)window->words[9] * window->words[4] >=
             (uint64_t)measured_fraction * window->words[3])) {
        int32_t fractional =
            (int32_t)(target_fraction - measured_fraction);
        uint64_t whole = (uint64_t)
            (target_time - measured_time) * window->words[4] / 90000u;

        if (whole > OPENIMP_T41_RC_LEVEL_MAX)
            return OPENIMP_T41_RC_LEVEL_MAX;
        return openimp_t41_divide_signed(fractional, 90000) +
               (int32_t)whole;
    } else {
        int32_t fractional =
            (int32_t)(measured_fraction - target_fraction);
        uint64_t whole = (uint64_t)
            (measured_time - target_time) * window->words[4] / 90000u;

        if (whole > OPENIMP_T41_RC_LEVEL_MAX)
            return -OPENIMP_T41_RC_LEVEL_MAX;
        return openimp_t41_divide_signed(fractional, -90000) -
               (int32_t)whole;
    }
}

int openimp_t41_rate_control_predict_bits(
    uint32_t model_bits, uint16_t model_qp, uint16_t requested_qp,
    uint32_t scale, int32_t max_qp_steps, uint32_t *predicted_bits)
{
    uint32_t steps;
    uint32_t distance;
    uint64_t product;

    if (!predicted_bits || scale == 0u || max_qp_steps < 0)
        return -1;

    distance = model_qp < requested_qp
        ? (uint32_t)requested_qp - model_qp
        : (uint32_t)model_qp - requested_qp;
    steps = distance < (uint32_t)max_qp_steps
        ? distance : (uint32_t)max_qp_steps;

    while (steps-- != 0u) {
        if (model_qp < requested_qp) {
            product = (uint64_t)model_bits * 10000u;
            model_bits = (uint32_t)(product / scale);
        } else {
            product = (uint64_t)model_bits * scale;
            model_bits = (uint32_t)(product / 10000u);
        }
    }
    *predicted_bits = model_bits;
    return 0;
}

static uint32_t openimp_t41_rate_control_clamp_scale(
    uint32_t scale, uint32_t lower_scale, uint32_t upper_scale)
{
    /* signed like the OEM: a wrapped quotient (more than 2^31) selects the
     * lower bound */
    if ((int32_t)scale < (int32_t)lower_scale)
        return lower_scale;
    if ((int32_t)scale > (int32_t)upper_scale)
        return upper_scale;
    return scale;
}

#define OPENIMP_T41_RC_NEWTON_CAP 256u

int openimp_t41_rate_control_update_model_scale(
    uint32_t previous_bits, int16_t previous_qp,
    uint32_t completed_bits, int16_t completed_qp,
    uint32_t current_scale, uint32_t lower_scale, uint32_t upper_scale,
    uint32_t *updated_scale)
{
    uint64_t ratio;
    uint64_t product;
    uint32_t ratio_base;
    uint32_t iteration;
    uint32_t distance;
    uint32_t scale;

    if (!updated_scale || previous_bits == 0u || completed_bits == 0u ||
        previous_qp < 0 || completed_qp < 0 ||
        current_scale == 0u || lower_scale == 0u ||
        lower_scale > upper_scale)
        return -1;

    if (previous_qp == completed_qp) {
        *updated_scale = current_scale;
        return 0;
    }

    if (completed_bits < previous_bits && previous_qp < completed_qp) {
        distance = (uint32_t)completed_qp - (uint32_t)previous_qp;
        product = (uint64_t)previous_bits * 10000u;
        ratio_base = (uint32_t)(product / completed_bits);
    } else if (previous_bits < completed_bits &&
               completed_qp < previous_qp) {
        distance = (uint32_t)previous_qp - (uint32_t)completed_qp;
        product = (uint64_t)completed_bits * 10000u;
        ratio_base = (uint32_t)(product / previous_bits);
    } else {
        /* OEM uses a wrapping 32-bit add before the divide. */
        *updated_scale = (current_scale + lower_scale) / 2u;
        return 0;
    }
    ratio = (uint64_t)ratio_base * 10000u;
    scale = current_scale;

    for (iteration = 0u;; ++iteration) {
        uint32_t power = 10000u;
        uint32_t candidate;
        uint32_t quotient;
        uint32_t numerator;
        uint32_t step;

        /* Beyond vendor (#2370): the 32-bit power can make the OEM Newton
         * loop cycle forever; terminating inputs need <= 44 steps (80 M
         * host cases).  After the cap keep the last in-bound scale. */
        if (iteration >= OPENIMP_T41_RC_NEWTON_CAP) {
            *updated_scale = scale;
            return 0;
        }

        /* Fixed-point scale^(distance - 1).  Each OEM __udivdi3 return is
         * consumed through v0, so retain its low 32 bits at every step. */
        for (step = 1u; step < distance; ++step) {
            product = (uint64_t)power * scale;
            power = (uint32_t)(product / 10000u);
        }
        if (power == 0u) {
            /* The OEM's failed-root clamp falls through with its upper
             * bound in a0, so a vanished fixed-point power selects it. */
            *updated_scale = upper_scale;
            return 0;
        }

        quotient = (uint32_t)(ratio / power);
        numerator = (distance - 1u) * scale + quotient;
        candidate = numerator / distance;

        /* `candidate - scale + 1 < 3` is the OEM's unsigned test for a
         * change in [-1, 1].  It also stops before accepting an out-of-bound
         * Newton iterate; that final value is clamped exactly once. */
        if (candidate - scale + 1u < 3u ||
            (int32_t)candidate >= (int32_t)upper_scale ||
            (int32_t)candidate <= (int32_t)lower_scale) {
            *updated_scale = openimp_t41_rate_control_clamp_scale(
                candidate, lower_scale, upper_scale);
            return 0;
        }
        scale = candidate;
    }
}

int openimp_t41_rate_control_search_qp(
    uint32_t model_bits, int16_t model_qp, uint32_t target_bits,
    uint32_t scale, int16_t min_qp, int16_t max_qp, int16_t *selected_qp)
{
    uint64_t product;

    if (!selected_qp || scale == 0u || min_qp > max_qp ||
        model_qp < min_qp || model_qp > max_qp)
        return -1;

    if (target_bits >= model_bits) {
        while (model_qp > min_qp && model_bits < target_bits) {
            --model_qp;
            product = (uint64_t)model_bits * scale;
            model_bits = (uint32_t)(product / 10000u);
        }
    } else {
        while (model_qp < max_qp && target_bits < model_bits) {
            ++model_qp;
            product = (uint64_t)model_bits * 10000u;
            model_bits = (uint32_t)(product / scale);
        }
    }
    *selected_qp = model_qp;
    return 0;
}

int openimp_t41_rate_control_predict_model_set(
    const OpenIMPT41RateControlModelSet *models, int32_t qp_delta,
    uint32_t prediction_cap, uint32_t predictions[3])
{
    size_t index;

    if (!models || !predictions || models->max_qp_steps < 0)
        return -1;

    for (index = 0u; index < 3u; ++index) {
        int64_t requested = (int64_t)models->current_qp + qp_delta;
        uint32_t predicted;

        if (index == 0u)
            requested += models->first_model_qp_bias;
        if (requested < 0)
            requested = 0;
        if (requested > (int64_t)UINT16_MAX)
            requested = (int64_t)UINT16_MAX;
        if (openimp_t41_rate_control_predict_bits(
                models->models[index].bits, models->models[index].qp,
                (uint16_t)requested, models->models[index].scale,
                models->max_qp_steps, &predicted) != 0)
            return -1;
        predictions[index] = predicted < prediction_cap
            ? predicted : prediction_cap;
    }
    return 0;
}

/* The I / P size ratio for an I QP that is delta steps lower (> 0) */
static void openimp_t41_rate_control_scale_ratio(uint32_t *ratio,
                                                 int32_t delta,
                                                 uint32_t scale)
{
    for (; delta < 0; ++delta)
        *ratio = (uint32_t)((uint64_t)*ratio * 10000u / scale);
    for (; delta > 0; --delta)
        *ratio = (uint32_t)((uint64_t)*ratio * scale / 10000u);
}

int openimp_t41_rate_control_adjust_model(
    uint32_t *model_bits, uint32_t *previous_bound_distance,
    int16_t current_qp, int16_t min_qp, int16_t max_qp,
    uint32_t scale, int32_t max_adjustment, uint32_t feedback_percent)
{
    int32_t distance_to_min;
    int32_t distance_to_max;
    int32_t bound_distance;
    int32_t permitted_adjustment;
    int32_t delta;

    if (!model_bits || !previous_bound_distance || scale == 0u ||
        max_adjustment < 0 || max_adjustment > INT32_MAX / 4 ||
        min_qp > max_qp)
        return -1;

    permitted_adjustment = max_adjustment;
    if (feedback_percent >= 81u) {
        permitted_adjustment = 0;
    } else if (feedback_percent < 61u) {
        if (feedback_percent >= 41u)
            permitted_adjustment *= 2;
        else if (feedback_percent >= 21u)
            permitted_adjustment *= 3;
        else
            permitted_adjustment *= 4;
    }

    /* negative while the P QP is outside the I window: the next I picture
     * then lands on its edge */
    distance_to_min = current_qp - min_qp;
    distance_to_max = max_qp - current_qp;
    bound_distance = distance_to_min < distance_to_max
        ? distance_to_min : distance_to_max;
    if (permitted_adjustment < bound_distance)
        bound_distance = permitted_adjustment;

    delta = bound_distance - (int32_t)*previous_bound_distance;
    openimp_t41_rate_control_scale_ratio(model_bits, delta, scale);
    *previous_bound_distance = (uint32_t)bound_distance;
    return 0;
}

static int16_t openimp_t41_rate_control_clamp_qp_signed(
    int64_t qp, int16_t min_qp, int16_t max_qp)
{
    if (qp < min_qp)
        return min_qp;
    if (qp > max_qp)
        return max_qp;
    return (int16_t)qp;
}

int openimp_t41_rate_control_update_p_picture_model(
    OpenIMPT41RateControlPSelector *selector,
    OpenIMPT41RateControlPModelUpdater *updater,
    uint32_t completed_bits,
    const OpenIMPT41RateControlFeedback *feedback,
    int rotate_modes)
{
    OpenIMPT41RateControlPSelector next_selector;
    OpenIMPT41RateControlPModelUpdater next_updater;
    OpenIMPT41RateControlModel *p_model;
    uint32_t predicted;
    uint32_t model_bits;
    int16_t current_qp;
    int16_t requested_qp;

    if (!selector || !updater || !feedback || completed_bits == 0u ||
        selector->models.max_qp_steps < 0 ||
        selector->min_qp < 0 || selector->max_qp < 0 ||
        selector->models.current_qp < selector->min_qp ||
        selector->models.current_qp > selector->max_qp ||
        selector->models.models[0].qp > INT16_MAX ||
        selector->models.models[1].qp > INT16_MAX ||
        updater->feedback_model.qp > INT16_MAX ||
        updater->baseline_min_qp < 0 || updater->baseline_max_qp < 0 ||
        updater->feedback_min_qp < 0 || updater->feedback_max_qp < 0 ||
        updater->baseline_min_qp > updater->baseline_max_qp ||
        updater->feedback_min_qp > updater->feedback_max_qp ||
        updater->lower_scale == 0u ||
        updater->lower_scale > updater->upper_scale)
        return -1;

    next_selector = *selector;
    next_updater = *updater;
    current_qp = next_selector.models.current_qp;
    p_model = &next_selector.models.models[1];

    /* o0OI 0xff8d4: a picture that is >= 95 % skip teaches nothing */
    if (feedback->field_20_percent >= 95u)
        goto store;
    if (p_model->bits != 0u) {
        if (openimp_t41_rate_control_update_model_scale(
                p_model->bits, (int16_t)p_model->qp,
                completed_bits, current_qp, p_model->scale,
                next_updater.lower_scale, next_updater.upper_scale,
                &p_model->scale) != 0)
            return -1;
    }

    if (next_updater.feedback_model.bits != 0u) {
        requested_qp = openimp_t41_rate_control_clamp_qp_signed(
            (int64_t)current_qp -
                (int32_t)next_updater.feedback_model_bound_distance,
            next_updater.feedback_min_qp, next_updater.feedback_max_qp);
        if (openimp_t41_rate_control_predict_bits(
                next_updater.feedback_model.bits,
                next_updater.feedback_model.qp, (uint16_t)requested_qp,
                next_updater.feedback_model.scale,
                next_selector.models.max_qp_steps, &predicted) != 0)
            return -1;
        if (next_updater.modes[2] == 2u) {
            if (predicted / completed_bits >= 501u) {
                next_selector.adaptive_model_bits = 500000u;
            } else {
                next_selector.adaptive_model_bits = (uint32_t)(
                    (uint64_t)predicted * 1000u / completed_bits);
            }
        }
    }

    if (next_selector.models.models[0].bits != 0u) {
        const OpenIMPT41RateControlModel *baseline =
            &next_selector.models.models[0];

        requested_qp = openimp_t41_rate_control_clamp_qp_signed(
            (int64_t)current_qp +
                next_selector.models.first_model_qp_bias,
            next_updater.baseline_min_qp, next_updater.baseline_max_qp);
        if (openimp_t41_rate_control_predict_bits(
                baseline->bits, baseline->qp, (uint16_t)requested_qp,
                baseline->scale, next_selector.models.max_qp_steps,
                &predicted) != 0)
            return -1;
        if (predicted == 0u || completed_bits / predicted >= 501u) {
            next_updater.baseline_ratio = 2u;
        } else {
            next_updater.baseline_ratio = (uint32_t)(
                (uint64_t)predicted * 1000u / completed_bits);
        }
    }

    /* The OEM reuses byte +0x181 as selector hysteresis.  Its P updater
     * clears that byte when this picture-class scale reaches +0x1a0. */
    if (p_model->scale == next_updater.upper_scale)
        next_selector.negative_delta_latch = 0u;

store:
    model_bits = completed_bits;
    if (feedback->field_1c_percent >= 81u) {
        next_updater.feedback_model.bits = completed_bits;
        next_updater.feedback_model.qp = (uint16_t)current_qp;
    }
    if (next_updater.modes[0] == 1u &&
        ((int64_t)feedback->field_20_percent >
             (int64_t)next_updater.feedback_reference_percent + 60 ||
         (int64_t)feedback->field_20_percent <
             (int64_t)next_updater.feedback_reference_percent - 60 ||
         feedback->field_20_percent >= 99u)) {
        uint32_t sum = completed_bits +
                       next_updater.previous_completed_bits;
        int32_t signed_sum;

        /* `addu` deliberately wraps before the OEM's signed divide by two. */
        memcpy(&signed_sum, &sum, sizeof(signed_sum));
        model_bits = (uint32_t)(signed_sum / 2);
        /* o0OI 0xffb38: the averaged outlier leaves the I model alone */
        next_updater.feedback_model = updater->feedback_model;
    }
    p_model->bits = model_bits;
    p_model->qp = (uint16_t)current_qp;

    next_updater.previous_completed_bits = completed_bits;
    next_updater.cumulative_qp += (uint32_t)current_qp;
    ++next_updater.completed_p_pictures;

    if (rotate_modes) {
        uint32_t previous_mode = next_updater.modes[1];

        next_updater.modes[0] = 1u;
        next_updater.modes[1] = 1u;
        next_updater.modes[2] = previous_mode;
    }
    next_selector.residual_policy_mode = next_updater.modes[2];
    *selector = next_selector;
    *updater = next_updater;
    return 0;
}

int openimp_t41_rate_control_update_idr_picture_model(
    OpenIMPT41RateControlPSelector *selector,
    OpenIMPT41RateControlPModelUpdater *updater,
    uint32_t completed_bits,
    const OpenIMPT41RateControlFeedback *feedback,
    int rotate_modes)
{
    OpenIMPT41RateControlPSelector next_selector;
    OpenIMPT41RateControlPModelUpdater next_updater;
    const OpenIMPT41RateControlModel *p_model;
    int16_t current_qp;
    int16_t feedback_qp;
    uint32_t predicted;

    if (!selector || !updater || !feedback || completed_bits == 0u ||
        selector->models.max_qp_steps < 0 ||
        selector->min_qp < 0 || selector->max_qp < 0 ||
        selector->models.current_qp < selector->min_qp ||
        selector->models.current_qp > selector->max_qp ||
        selector->models.models[1].qp > INT16_MAX ||
        updater->feedback_min_qp < 0 || updater->feedback_max_qp < 0 ||
        updater->feedback_min_qp > updater->feedback_max_qp ||
        updater->upper_scale == 0u)
        return -1;

    next_selector = *selector;
    next_updater = *updater;
    current_qp = next_selector.models.current_qp;
    feedback_qp = openimp_t41_rate_control_clamp_qp_signed(
        next_updater.coded_i_qp_valid ? next_updater.coded_i_qp
            : (int64_t)current_qp -
                (int32_t)next_updater.feedback_model_bound_distance,
        next_updater.feedback_min_qp, next_updater.feedback_max_qp);
    p_model = &next_selector.models.models[1];

    if (feedback->field_20_percent < 95u && p_model->bits != 0u) {
        if (openimp_t41_rate_control_predict_bits(
                p_model->bits, p_model->qp, (uint16_t)current_qp,
                p_model->scale, next_selector.models.max_qp_steps,
                &predicted) != 0)
            return -1;
        if (predicted == 0u || completed_bits / predicted >= 501u) {
            next_selector.adaptive_model_bits = 500000u;
        } else {
            next_selector.adaptive_model_bits = (uint32_t)(
                (uint64_t)completed_bits * 1000u / predicted);
        }
    }

    if (feedback->field_20_percent < 95u) {
        /* o0OI 0xffbf8: with P pictures the I scale is only learned when the
         * I QP comes from the I model */
        if (next_selector.i_qp_from_model &&
            next_updater.feedback_model.bits != 0u &&
            openimp_t41_rate_control_update_model_scale(
                next_updater.feedback_model.bits,
                (int16_t)next_updater.feedback_model.qp, completed_bits,
                feedback_qp, next_updater.feedback_model.scale,
                next_updater.lower_scale, next_updater.upper_scale,
                &next_updater.feedback_model.scale) != 0)
            return -1;
        if (next_updater.feedback_model.scale == next_updater.upper_scale)
            next_selector.negative_delta_latch = 0u;
    }
    next_updater.feedback_model.bits = completed_bits;
    next_updater.feedback_model.qp = (uint16_t)feedback_qp;
    next_updater.previous_completed_bits = completed_bits;
    next_updater.cumulative_qp = 0u;
    next_updater.completed_p_pictures = 0u;

    if (rotate_modes) {
        uint32_t previous_mode = next_updater.modes[1];

        next_updater.modes[0] = 2u;
        next_updater.modes[1] = 2u;
        next_updater.modes[2] = previous_mode;
    }
    next_selector.residual_policy_mode = next_updater.modes[2];
    *selector = next_selector;
    *updater = next_updater;
    return 0;
}

static int openimp_t41_rate_control_residual(
    uint32_t pictures_remaining, uint32_t picture_bits,
    int32_t history_bits, uint32_t predicted_bits, int64_t *residual)
{
    uint64_t budget;
    uint64_t prediction;
    int64_t value;

    /* history_bits is the signed leaky-bucket level from
     * openimp_t41_rate_control_window_target(): negative means the channel
     * has already spent more than its budget.  That is exactly the state in
     * which the controller has to raise QP, so it must not be rejected -
     * doing so failed every P-picture completion once the stream overshot
     * and left QP frozen at its initial value (8-12 Mbit/s at a 400 kbit/s
     * CBR target on cam-F).  pictures_remaining <= gop_length and both bit
     * counts are 32-bit, so the 64-bit sums below cannot overflow. */
    if (!residual)
        return -1;
    budget = (uint64_t)pictures_remaining * picture_bits;
    prediction = (uint64_t)pictures_remaining * predicted_bits;
    if (budget > (uint64_t)INT64_MAX / 2u ||
        prediction > (uint64_t)INT64_MAX / 2u)
        return -1;
    value = (int64_t)budget + history_bits;
    *residual = value - (int64_t)prediction;
    return 0;
}

/* OEM iiIo (0x102050) and its caller: a picture that is nearly all skip with
 * IMP_ENC_RC_OPT_SC_PREVENTION goes back to iInitialQP, one step at a time */
static int32_t openimp_t41_rate_control_steer(
    int32_t candidate, int32_t current, int32_t start, int64_t residual,
    uint32_t cap)
{
    if (current < start)
        candidate = 1;
    else if (current == start)
        candidate = 0;
    else if (candidate < 0)
        candidate = -1;
    return candidate > 0 && residual >= (int64_t)cap ? 0 : candidate;
}

int openimp_t41_rate_control_select_p_picture(
    OpenIMPT41RateControlPSelector *selector, uint32_t completed_bits,
    uint32_t feedback_percent, OpenIMPT41RateControlSelection *selection)
{
    OpenIMPT41RateControlPSelector next;
    OpenIMPT41RateControlSelection result;
    uint64_t numerator;
    uint64_t quotient;
    uint64_t comparison;
    uint64_t refinement_threshold;
    int64_t target;
    int64_t residual;
    uint32_t denominator;
    uint32_t band;
    uint32_t scale;
    uint32_t quarter;
    uint32_t three_quarters;
    uint32_t max_positive_delta;
    int32_t candidate = 0;

    if (!selector || !selection || completed_bits == 0u ||
        selector->models.max_qp_steps <= 0 ||
        selector->models.max_qp_steps > INT16_MAX ||
        selector->min_qp > selector->models.current_qp ||
        selector->models.current_qp > selector->max_qp ||
        selector->gop_length == 0u || selector->pictures_remaining == 0u ||
        selector->pictures_remaining > selector->gop_length ||
        selector->prediction_cap_bits < selector->buffer_budget_bits ||
        selector->models.models[1].scale == 0u ||
        selector->gop_length > UINT32_MAX / 1000u ||
        selector->adaptive_model_bits >
            UINT32_MAX - (selector->gop_length - 1u) * 1000u)
        return -1;

    denominator = (selector->gop_length - 1u) * 1000u +
                  selector->adaptive_model_bits;
    if (denominator == 0u ||
        selector->allocation_budget_bits >
            UINT64_MAX / ((uint64_t)selector->gop_length * 1000u))
        return -1;
    numerator = (uint64_t)selector->gop_length * 1000u *
                selector->allocation_budget_bits;
    quotient = numerator / denominator;
    if (quotient > (uint64_t)INT64_MAX ||
        (selector->allocation_compensation_bits > 0 &&
         quotient > (uint64_t)INT64_MAX -
             (uint32_t)selector->allocation_compensation_bits))
        return -1;
    target = (int64_t)quotient +
             selector->allocation_compensation_bits;
    if (selector->i_qp_from_model)      /* o1II 0x116134: the rest of the GOP */
        target = (int32_t)selector->allocation_budget_bits;
    if (target < 1)
        target = 1;
    if (target > UINT32_MAX)
        return -1;

    memset(&result, 0, sizeof(result));
    result.picture_target_bits = (uint32_t)target;
    result.adjusted_completed_bits = completed_bits;
    if (openimp_t41_rate_control_predict_model_set(
            &selector->models, 0, selector->prediction_cap_bits,
            result.predictions_before) != 0 ||
        openimp_t41_rate_control_residual(
            selector->pictures_remaining,
            selector->residual_picture_bits,
            selector->history_target_bits, result.predictions_before[1],
            &residual) != 0)
        return -1;

    band = selector->threshold_span_bits / 10u;
    if (band > selector->prediction_cap_bits -
                   selector->buffer_budget_bits)
        band = selector->prediction_cap_bits -
               selector->buffer_budget_bits;
    scale = selector->models.models[1].scale;

    if (completed_bits < result.picture_target_bits &&
        residual > (int64_t)selector->buffer_budget_bits + band) {
        do {
            --candidate;
            result.adjusted_completed_bits = (uint32_t)(
                (uint64_t)result.adjusted_completed_bits * scale / 10000u);
            if (result.adjusted_completed_bits == 0u)
                return -1;
            comparison = (uint64_t)result.picture_target_bits * 10000u /
                         result.adjusted_completed_bits;
            if (scale >= comparison)
                break;
        } while (candidate > -selector->models.max_qp_steps);
    } else if (residual <
               (int64_t)selector->buffer_budget_bits -
                   (band < selector->buffer_budget_bits
                        ? band : selector->buffer_budget_bits)) {
        if (result.picture_target_bits < completed_bits) {
            do {
                ++candidate;
                result.adjusted_completed_bits = (uint32_t)(
                    (uint64_t)result.adjusted_completed_bits * 10000u /
                    scale);
                comparison =
                    (uint64_t)result.adjusted_completed_bits * 10000u /
                    result.picture_target_bits;
                if (scale >= comparison)
                    break;
            } while (candidate < selector->models.max_qp_steps);
        } else {
            candidate = 1;
        }
    }

    if (openimp_t41_rate_control_predict_model_set(
            &selector->models, candidate,
            selector->prediction_cap_bits,
            result.predictions_after) != 0 ||
        (!selector->i_qp_from_model && openimp_t41_rate_control_residual(
            selector->pictures_remaining,
            selector->residual_picture_bits,
            selector->history_target_bits, result.predictions_after[1],
            &residual) != 0))
        return -1;

    quarter = selector->prediction_cap_bits / 4u;
    three_quarters = quarter * 3u;
    refinement_threshold = quarter +
        (uint64_t)result.predictions_after[1] *
            selector->adaptive_model_bits / 1000u;
    if (selector->i_qp_from_model) {
        uint32_t sixth = selector->prediction_cap_bits / 6u;

        if (selector->history_target_bits < (int64_t)sixth)
            ++candidate;
        else if (selector->history_target_bits > (int64_t)sixth * 5)
            --candidate;
    } else if (residual < 0 || (uint64_t)residual < refinement_threshold) {
        if (candidate <= 0) {
            ++candidate;
        } else if (residual > three_quarters) {
            --candidate;
        }
    } else if (residual > three_quarters && candidate >= 0) {
        --candidate;
    }

    next = *selector;
    if (next.gop_length >= 3u) {
        if (candidate < 0) {
            next.negative_delta_latch = 1u;
        } else if (next.negative_delta_latch != 0u) {
            next.negative_delta_latch = 0u;
            candidate = feedback_percent < 30u && residual > 0 ? 0 : 1;
        }
        if (next.residual_policy_mode == 2u && residual > 0)
            candidate = 0;
    }
    if (next.steer_to_start)
        candidate = openimp_t41_rate_control_steer(
            candidate, next.models.current_qp, next.start_qp, residual,
            next.prediction_cap_bits);

    max_positive_delta = (uint32_t)next.models.max_qp_steps;
    if (feedback_percent >= 86u && next.low_feedback_latch != 0u) {
        if ((int64_t)next.history_target_bits >=
            next.buffer_budget_bits / 2u) {
            if ((int64_t)next.history_target_bits >=
                (int64_t)next.buffer_budget_bits * 3 / 4) {
                max_positive_delta = candidate <= 0 ? 0u : 1u;
            } else {
                max_positive_delta /= 2u;
            }
        }
        next.low_feedback_latch = 0u;
    } else if (feedback_percent < 30u) {
        next.low_feedback_latch = 1u;
    }

    if (candidate > (int32_t)max_positive_delta)
        candidate = (int32_t)max_positive_delta;
    if (candidate < -next.models.max_qp_steps)
        candidate = -next.models.max_qp_steps;

    target = (int64_t)next.models.current_qp + candidate;
    if (target < next.min_qp)
        target = next.min_qp;
    if (target > next.max_qp)
        target = next.max_qp;
    next.models.current_qp = (int16_t)target;
    result.residual_bits = residual;
    result.qp_delta = candidate;
    result.selected_qp = (int16_t)target;
    *selector = next;
    *selection = result;
    return 0;
}

int openimp_t41_rate_control_complete_p_picture(
    OpenIMPT41RateControlWindow *window,
    OpenIMPT41RateControlPSelector *selector,
    OpenIMPT41RateControlPModelUpdater *updater,
    uint32_t completed_bits,
    const OpenIMPT41RateControlFeedback *feedback,
    int adjust_feedback_model,
    int rotate_modes,
    OpenIMPT41RateControlSelection *selection)
{
    OpenIMPT41RateControlWindow next_window;
    OpenIMPT41RateControlPSelector next_selector;
    OpenIMPT41RateControlPModelUpdater next_updater;
    OpenIMPT41RateControlSelection next_selection;

    if (!window || !selector || !updater || !feedback || !selection ||
        completed_bits == 0u || selector->gop_length == 0u ||
        (adjust_feedback_model &&
         updater->max_model_adjustment > INT32_MAX))
        return -1;

    next_window = *window;
    next_selector = *selector;
    next_updater = *updater;
    if (openimp_t41_rate_control_update_p_picture_model(
            &next_selector, &next_updater, completed_bits, feedback,
            rotate_modes) != 0)
        return -1;

    if (adjust_feedback_model &&
        openimp_t41_rate_control_adjust_model(
            &next_selector.adaptive_model_bits,
            &next_updater.feedback_model_bound_distance,
            next_selector.models.current_qp,
            next_updater.feedback_min_qp,
            next_updater.feedback_max_qp,
            next_updater.feedback_model.scale,
            (int32_t)next_updater.max_model_adjustment,
            feedback->field_1c_percent) != 0)
        return -1;

    if (openimp_t41_rate_control_window_update(
            &next_window, completed_bits) != 0)
        return -1;
    ++next_updater.gop_picture_count;
    next_selector.pictures_remaining =
        next_updater.gop_picture_count < next_selector.gop_length
            ? next_selector.gop_length - next_updater.gop_picture_count
            : 1u;
    next_selector.history_target_bits =
        openimp_t41_rate_control_window_target(&next_window);

    if (next_selector.i_qp_from_model &&
        feedback->field_1c_percent >= 81u) {
        int64_t rest = (int32_t)next_selector.allocation_budget_bits;

        int64_t bits = (int64_t)next_selector.models.models[1].bits;

        if (bits > rest) {
            rest -= (bits - rest) /
                    next_selector.pictures_remaining;
            next_selector.allocation_budget_bits = (uint32_t)rest;
        }
    }
    /* OIIo (0x101bb0): an averaged outlier counts with its average */
    if (openimp_t41_rate_control_select_p_picture(
            &next_selector, next_selector.models.models[1].bits, feedback->field_1c_percent,
            &next_selection) != 0)
        return -1;
    if (feedback->field_1c_percent < 81u)
        next_updater.last_picture_target_bits =
            next_selection.picture_target_bits;
    next_updater.feedback_reference_percent =
        feedback->field_20_percent;

    *window = next_window;
    *selector = next_selector;
    *updater = next_updater;
    *selection = next_selection;
    return 0;
}

int openimp_t41_rate_control_complete_idr_picture(
    OpenIMPT41RateControlWindow *window,
    OpenIMPT41RateControlPSelector *selector,
    OpenIMPT41RateControlPModelUpdater *updater,
    uint32_t completed_bits,
    const OpenIMPT41RateControlFeedback *feedback,
    int rotate_modes,
    OpenIMPT41RateControlSelection *selection)
{
    OpenIMPT41RateControlWindow next_window;
    OpenIMPT41RateControlPSelector next_selector;
    OpenIMPT41RateControlPModelUpdater next_updater;
    OpenIMPT41RateControlSelection next_selection;
    uint64_t numerator;
    uint64_t weighted_target;
    uint64_t magnitude;
    uint32_t iteration_count;
    uint32_t denominator;
    int64_t allocation_target;
    int64_t error;
    int64_t compensation;

    if (!window || !selector || !updater || !feedback || !selection ||
        completed_bits == 0u || selector->gop_length < 2u ||
        selector->gop_length > UINT32_MAX / 1000u)
        return -1;

    next_window = *window;
    next_selector = *selector;
    next_updater = *updater;
    if (openimp_t41_rate_control_update_idr_picture_model(
            &next_selector, &next_updater, completed_bits, feedback,
            rotate_modes) != 0 ||
        openimp_t41_rate_control_window_update(
            &next_window, completed_bits) != 0)
        return -1;

    iteration_count = next_selector.gop_length - 1u;
    memset(&next_selection, 0, sizeof(next_selection));
    if (next_selector.i_qp_from_model) {
        /* o1II: what the I picture leaves for each P picture of the GOP */
        int64_t rest = (int64_t)((uint64_t)next_selector.gop_length *
            next_window.words[2] * next_window.words[4] /
            next_window.words[3]) - completed_bits;

        rest /= (int64_t)iteration_count;
        next_selector.allocation_budget_bits =
            rest < 1 ? 1u : rest > INT32_MAX ? INT32_MAX : (uint32_t)rest;
    } else {
        if (next_selector.adaptive_model_bits >
            UINT32_MAX - iteration_count * 1000u)
            return -1;
        denominator = iteration_count * 1000u +
                      next_selector.adaptive_model_bits;
        if (denominator == 0u ||
            next_selector.allocation_budget_bits >
                UINT64_MAX / ((uint64_t)next_selector.gop_length * 1000u))
            return -1;
        numerator = (uint64_t)next_selector.gop_length * 1000u *
                    next_selector.allocation_budget_bits;
        allocation_target = (int64_t)(numerator / denominator) +
                            next_selector.allocation_compensation_bits;
        /* A large overshoot drives the compensation below the allocation;
         * clamp like the P-picture selector does (target < 1 -> 1) instead of
         * failing the IDR completion and freezing the controller. */
        if (allocation_target < 0)
            allocation_target = 0;
        if (allocation_target > UINT32_MAX)
            return -1;

        weighted_target = (uint64_t)allocation_target *
                          next_selector.adaptive_model_bits / 1000u;
        if (weighted_target == 0u)
            weighted_target = 1u;
        if (weighted_target > UINT32_MAX)
            return -1;
        error = (int64_t)weighted_target - completed_bits;
        magnitude = error < 0 ? (uint64_t)(-error) : (uint64_t)error;
        magnitude = magnitude * (iteration_count * 1000u) / denominator;
        compensation = (int64_t)(magnitude / iteration_count);
        if (error < 0)
            compensation = -compensation;
        if (compensation < INT32_MIN || compensation > INT32_MAX)
            return -1;
        next_selector.allocation_compensation_bits = (int32_t)compensation;
        next_selection.picture_target_bits = (uint32_t)weighted_target;
        next_selection.residual_bits = error;
    }

    if (next_selector.gop_length >= 3u)
        next_selector.negative_delta_latch = 0u;
    next_updater.gop_picture_count = 1u;
    next_selector.pictures_remaining = iteration_count;
    next_selector.history_target_bits =
        openimp_t41_rate_control_window_target(&next_window);
    if (next_selector.steer_to_start) {
        int64_t residual;

        if (openimp_t41_rate_control_predict_model_set(
                &next_selector.models, 0, next_selector.prediction_cap_bits,
                next_selection.predictions_before) != 0 ||
            openimp_t41_rate_control_residual(
                iteration_count, next_selector.residual_picture_bits,
                next_selector.history_target_bits,
                next_selection.predictions_before[1], &residual) != 0)
            return -1;
        next_selection.qp_delta = openimp_t41_rate_control_steer(
            0, next_selector.models.current_qp, next_selector.start_qp,
            residual, next_selector.prediction_cap_bits);
        next_selector.models.current_qp +=
            (int16_t)next_selection.qp_delta;
    }
    next_selection.adjusted_completed_bits = completed_bits;
    next_selection.selected_qp = next_selector.models.current_qp;

    *window = next_window;
    *selector = next_selector;
    *updater = next_updater;
    *selection = next_selection;
    return 0;
}

/* IMP_ENC_RC_OPT_SC_PREVENTION in the default I QP mode: a picture that is
 * nearly all skip steers back to the start QP (OEM OIIo, +431) */
static int openimp_t41_rate_control_steer_to_start(
    const OpenIMPT41RateController *controller,
    const OpenIMPT41RateControlFeedback *feedback)
{
    return (controller->rc_options & 0x15u) == 0x11u &&
           (feedback->field_20_percent >= 96u ||
            (feedback->field_20_percent >= 86u &&
             (int32_t)feedback->field_14_bit_percent < 70));
}

/* A picture of a channel with P pictures that needs filler: the OEM updates
 * model and history (filler included) and takes the fixed QP step instead of
 * the search (o1II 0x105240). */
static int openimp_t41_rate_control_complete_filler(
    OpenIMPT41RateController *controller, uint32_t completed_bits,
    uint32_t filler_bits, int is_idr,
    const OpenIMPT41RateControlFeedback *feedback,
    OpenIMPT41RateControlSelection *selection)
{
    OpenIMPT41RateControlWindow window = controller->window;
    OpenIMPT41RateControlPSelector selector = controller->selector;
    OpenIMPT41RateControlPModelUpdater updater = controller->updater;
    /* o0OI 0xffbdc..0xffbe8 stores QP + I/P delta as it is and o1II limits
     * it after its own step (0x10528c..0x1052ac): a small I picture coded at
     * max_qp 48 leaves 48 + 2 - 2 = 48 */
    int32_t qp = is_idr && updater.coded_i_qp_valid
        ? updater.coded_i_qp + (int32_t)updater.feedback_model_bound_distance
        : selector.models.current_qp;
    int32_t step = openimp_t41_rate_control_filler_step(
        openimp_t41_rate_control_steer_to_start(controller, feedback), qp,
        (int32_t)controller->initial_i_qp);

    if (is_idr) {
        if (openimp_t41_rate_control_update_idr_picture_model(
                &selector, &updater, completed_bits, feedback, 1) != 0)
            return -1;
        updater.gop_picture_count = 1u;
    } else {
        if (openimp_t41_rate_control_update_p_picture_model(
                &selector, &updater, completed_bits, feedback, 1) != 0 ||
            (controller->ip_delta_auto &&
             openimp_t41_rate_control_adjust_model(
                &selector.adaptive_model_bits,
                &updater.feedback_model_bound_distance,
                selector.models.current_qp, updater.feedback_min_qp,
                updater.feedback_max_qp, updater.feedback_model.scale,
                (int32_t)updater.max_model_adjustment,
                feedback->field_1c_percent) != 0))
            return -1;
        ++updater.gop_picture_count;
        updater.feedback_reference_percent = feedback->field_20_percent;
    }
    if (openimp_t41_rate_control_window_update(
            &window, completed_bits + filler_bits) != 0)
        return -1;
    selector.pictures_remaining =
        updater.gop_picture_count < selector.gop_length
            ? selector.gop_length - updater.gop_picture_count : 1u;
    selector.history_target_bits =
        openimp_t41_rate_control_window_target(&window);
    selector.models.current_qp = openimp_t41_rate_control_clamp_qp_signed(
        (int64_t)qp + step, selector.min_qp, selector.max_qp);

    memset(selection, 0, sizeof(*selection));
    selection->picture_target_bits = selector.residual_picture_bits;
    selection->adjusted_completed_bits = completed_bits;
    selection->qp_delta = step;
    selection->selected_qp = selector.models.current_qp;
    controller->window = window;
    controller->selector = selector;
    controller->updater = updater;
    return 0;
}

/* GOP length < 2: every picture is an IDR and runs the whole OEM update
 * (o0OI 0xff7a4, OIIo, o1II 0x105148, libimp T41 1.2.6), bit-exact against
 * tests/t41/oracle/rc_cbr_oracle.py (#2417).  Differences to a P picture:
 * the I model and the I window are used, the target is the budget of one
 * picture, the P model keeps its start value, and the QP is corrected by the
 * history level instead of the residual. */
static int openimp_t41_rate_control_complete_intra_only(
    OpenIMPT41RateController *controller, uint32_t completed_bits,
    uint32_t filler_bits, const OpenIMPT41RateControlFeedback *feedback,
    OpenIMPT41RateControlSelection *selection)
{
    OpenIMPT41RateControlWindow window = controller->window;
    OpenIMPT41RateControlPSelector selector = controller->selector;
    OpenIMPT41RateControlPModelUpdater updater = controller->updater;
    OpenIMPT41RateControlModel *model = &updater.feedback_model;
    const int16_t min_qp = (int16_t)controller->i_min_qp;
    const int16_t max_qp = (int16_t)controller->i_max_qp;
    const int32_t steps = selector.models.max_qp_steps;
    const uint32_t cap = selector.prediction_cap_bits;
    const uint32_t budget = selector.buffer_budget_bits;
    const uint32_t target = selector.residual_picture_bits;
    const int32_t sixth = (int32_t)(cap / 6u);
    const int32_t start = openimp_t41_rate_control_clamp_qp_signed(
        controller->initial_i_qp, min_qp, max_qp);
    const int steer = openimp_t41_rate_control_steer_to_start(controller,
                                                              feedback);
    int32_t current = selector.models.current_qp;
    int32_t candidate = 0;
    int64_t residual;
    uint32_t bits = completed_bits;
    uint32_t band;
    int16_t coded_qp;

    if (target == 0u || cap < budget)
        return -1;
    memset(selection, 0, sizeof(*selection));

    /* o0OI, picture type I */
    coded_qp = openimp_t41_rate_control_clamp_qp_signed(current, min_qp,
                                                        max_qp);
    if (feedback->field_20_percent < 95u) {
        if (model->bits != 0u &&
            openimp_t41_rate_control_update_model_scale(
                model->bits, (int16_t)model->qp, completed_bits, coded_qp,
                model->scale, updater.lower_scale, updater.upper_scale,
                &model->scale) != 0)
            return -1;
        if (model->scale == updater.upper_scale)
            selector.negative_delta_latch = 0u;
    }
    model->bits = completed_bits;
    model->qp = (uint16_t)coded_qp;
    updater.previous_completed_bits = completed_bits;
    updater.cumulative_qp = 0u;
    updater.completed_p_pictures = 0u;
    updater.modes[2] = updater.modes[1];
    updater.modes[0] = 2u;
    updater.modes[1] = 2u;
    selector.residual_policy_mode = updater.modes[2];

    if (openimp_t41_rate_control_window_update(
            &window, completed_bits + filler_bits) != 0)
        return -1;
    updater.gop_picture_count = 1u;
    selector.pictures_remaining = 1u;
    selector.history_target_bits =
        openimp_t41_rate_control_window_target(&window);

    if (filler_bits != 0u) {
        candidate = openimp_t41_rate_control_filler_step(steer, current,
                                                         start);
        residual = 0;
        goto step;
    }

    /* o1II: search along the I model scale */
    if (openimp_t41_rate_control_predict_model_set(
            &selector.models, 0, cap, selection->predictions_before) != 0)
        return -1;
    residual = (int64_t)target + selector.history_target_bits -
               selection->predictions_before[1];
    band = selector.threshold_span_bits / 10u;
    if (band > cap - budget)
        band = cap - budget;
    if (bits < target && residual > (int64_t)budget + band) {
        do {
            --candidate;
            bits = (uint32_t)((uint64_t)bits * model->scale / 10000u);
        } while ((uint64_t)target * 10000u / bits > model->scale &&
                 candidate > -steps);
    } else {
        band = selector.threshold_span_bits / 10u;
        if (band > budget)
            band = budget;
        if (residual < (int64_t)budget - band) {
            if (target < bits) {
                do {
                    ++candidate;
                    bits = (uint32_t)((uint64_t)bits * 10000u /
                                      model->scale);
                } while ((uint64_t)bits * 10000u / target > model->scale &&
                         candidate < steps);
            } else {
                candidate = 1;
            }
        }
    }
    if (openimp_t41_rate_control_predict_model_set(
            &selector.models, candidate, cap,
            selection->predictions_after) != 0)
        return -1;
    if (selector.history_target_bits < sixth)
        ++candidate;
    else if (selector.history_target_bits > sixth * 5)
        --candidate;

    if (steer)
        candidate = openimp_t41_rate_control_steer(candidate, current, start,
                                                   residual, cap);

    if (candidate > steps)
        candidate = steps;
    if (candidate < -steps)
        candidate = -steps;
step:
    selector.models.current_qp = openimp_t41_rate_control_clamp_qp_signed(
        (int64_t)current + candidate, min_qp, max_qp);

    selection->picture_target_bits = target;
    selection->adjusted_completed_bits = bits;
    selection->residual_bits = residual;
    selection->qp_delta = candidate;
    selection->selected_qp = selector.models.current_qp;
    controller->window = window;
    controller->selector = selector;
    controller->updater = updater;
    return 0;
}

static uint32_t openimp_t41_clamp_qp(uint32_t qp, uint32_t min_qp,
                                     uint32_t max_qp)
{
    if (qp < min_qp)
        return min_qp;
    if (qp > max_qp)
        return max_qp;
    return qp;
}

/* oIIo: +0x110, the I / P size ratio before the first I picture */
static uint32_t openimp_t41_initial_i_ratio(
    const OpenIMPT41RateController *controller)
{
    uint64_t ratio = (uint64_t)controller->selector.buffer_budget_bits *
                     1000u / controller->selector.residual_picture_bits;

    return ratio > 10000u ? 10000u : (uint32_t)ratio;
}

int openimp_t41_rate_controller_init(OpenIMPT41RateController *controller,
                                     uint32_t bitrate, uint32_t fps_num,
                                     uint32_t fps_den, uint32_t gop_length,
                                     uint32_t min_qp, uint32_t max_qp,
                                     uint32_t initial_qp)
{
    uint64_t target_bits;
    uint64_t fps_milli;
    uint32_t target_rate;
    uint64_t history_rate;
    uint32_t current_qp;
    size_t model;

    if (!controller || !bitrate || !fps_num || !fps_den ||
        min_qp > max_qp || max_qp > 51u || gop_length == 0u ||
        gop_length > UINT32_MAX / 1000u)
        return -1;

    /* OEM oIIo (0x100a1c): the target rate is taken in steps of 64 bit/s
     * and the picture budget is rounded down; the history size below comes
     * from the unrounded rate. */
    target_rate = bitrate & ~63u;
    target_bits = (uint64_t)target_rate * fps_den / fps_num;
    fps_milli = (uint64_t)fps_num * 1000u / fps_den;
    history_rate = (uint64_t)bitrate * 3u;
    if (!target_bits || target_bits > UINT32_MAX || !fps_milli ||
        fps_milli > UINT32_MAX || history_rate > UINT32_MAX)
        return -1;

    memset(controller, 0, sizeof(*controller));
    controller->bitrate = bitrate;
    controller->fps_num = fps_num;
    controller->fps_den = fps_den;
    controller->gop_length = gop_length;
    controller->target_bits = (uint32_t)target_bits;
    controller->min_qp = min_qp;
    controller->max_qp = max_qp;
    current_qp = openimp_t41_clamp_qp(initial_qp, min_qp, max_qp);
    controller->current_qp = current_qp;

    /* Exact oIIo defaults recovered from the T41 controller object. */
    controller->window.words[0] = (uint32_t)history_rate;
    controller->window.words[1] = 216000u;
    controller->window.words[2] = 1000u;
    controller->window.words[3] = (uint32_t)fps_milli;
    controller->window.words[4] = target_rate;
    controller->window.words[5] = 0x101u;
    controller->window.words[8] = 216000u;

    for (model = 0u; model < 3u; ++model) {
        controller->selector.models.models[model].bits =
            (uint32_t)target_bits;
        controller->selector.models.models[model].qp =
            (uint16_t)current_qp;
        controller->selector.models.models[model].scale = 11225u;
    }
    controller->selector.models.current_qp = (int16_t)current_qp;
    controller->selector.models.first_model_qp_bias = 2;
    controller->selector.models.max_qp_steps = 4;
    controller->selector.min_qp = (int16_t)min_qp;
    controller->selector.max_qp = (int16_t)max_qp;
    /* GOP 1 (every picture an IDR, #2371): the OEM controller accepts it
     * (o1II 0x248, 0x7e0, 0xaa0; iIIo 0x23d0) with one picture left in the
     * window (o1II 0x2ec-0x304). */
    controller->selector.gop_length = gop_length;
    controller->selector.pictures_remaining =
        gop_length < 2u ? 1u : gop_length - 1u;
    controller->selector.allocation_budget_bits = (uint32_t)target_bits;
    controller->selector.residual_picture_bits = (uint32_t)target_bits;
    controller->selector.prediction_cap_bits = (uint32_t)history_rate;
    controller->selector.buffer_budget_bits =
        (uint32_t)openimp_t41_rate_control_window_target(&controller->window);
    controller->selector.adaptive_model_bits =
        openimp_t41_initial_i_ratio(controller);
    controller->selector.threshold_span_bits = target_rate;
    controller->selector.residual_policy_mode = 10u;
    controller->selector.low_feedback_latch = 1u;

    /* the OEM starts without an I model */
    controller->updater.feedback_model.bits = 0u;
    controller->updater.feedback_model.qp = (uint16_t)current_qp;
    controller->updater.feedback_model.scale = 11225u;
    controller->updater.baseline_min_qp = (int16_t)min_qp;
    controller->updater.baseline_max_qp = (int16_t)max_qp;
    controller->updater.feedback_min_qp = (int16_t)min_qp;
    controller->updater.feedback_max_qp = (int16_t)max_qp;
    controller->updater.feedback_model_bound_distance =
        gop_length < 2u ? 0u : 4u;
    controller->ip_delta_auto = gop_length >= 2u;
    controller->updater.lower_scale = 11180u;
    controller->updater.upper_scale = 20000u;
    controller->updater.baseline_ratio = 333u;
    controller->updater.modes[0] = 10u;
    controller->updater.modes[1] = 10u;
    controller->updater.modes[2] = 10u;
    controller->updater.feedback_reference_percent = 60u;
    controller->updater.last_picture_target_bits = (uint32_t)target_bits;
    controller->updater.max_model_adjustment = 1u;
    controller->smoothed_p_bits = (uint32_t)target_bits;
    controller->i_min_qp = min_qp;
    controller->i_max_qp = max_qp;
    controller->initial_p_qp = current_qp;
    controller->initial_i_qp = initial_qp;
    controller->selector.start_qp = (int16_t)initial_qp;
    controller->rc_options = 1u;        /* IMP_ENC_RC_SCN_CHG_RES */
    controller->initialized = 1;
    return 0;
}

/* OEM I1Io (0x100a1c -> +0xa0 object): the history goes on at the new rate
 * and picture clock, with the level it has. */
static void openimp_t41_rate_control_window_retune(
    OpenIMPT41RateControlWindow *window, uint32_t den, uint32_t num,
    uint32_t rate)
{
    uint32_t *w = window->words;
    uint64_t clock = (uint64_t)w[8] * w[4];
    uint64_t used = (uint64_t)w[6] * w[4];
    uint32_t clock_new = (uint32_t)(clock / rate);
    uint32_t used_new = (uint32_t)(used / rate);
    uint32_t rest;

    if (w[8] + used_new < clock_new)
        w[8] = clock_new - used_new;
    rest = rate + w[7] + (uint32_t)(used % rate) +
           (uint32_t)((uint64_t)rate * w[9] / w[3]) -
           (uint32_t)(clock % rate) -
           (uint32_t)((uint64_t)w[4] * w[9] / w[3]);
    w[6] = used_new - 1u - clock_new + rest / rate + w[8];
    w[7] = rest % rate;
    if (w[3] != num) {
        uint32_t ticks = (uint32_t)((uint64_t)w[9] * num / w[3]);

        w[8] += ticks / num;
        w[9] = ticks % num;
    }
    w[2] = den;
    w[3] = num;
    w[4] = rate;
    memset(&w[12], 0, 4u * sizeof(w[0]));
}

/* A run-time bit rate, frame rate, GOP or QP range change: OEM setParam oIIo
 * on the running controller.  History, models and the buffer size stay, the
 * QP moves by what the P model predicts for the new picture budget.  Only a
 * QP range that cuts the running QP restarts the models. */
int openimp_t41_rate_controller_reconfigure(
    OpenIMPT41RateController *controller, uint32_t bitrate, uint32_t fps_num,
    uint32_t fps_den, uint32_t gop_length, uint32_t min_qp, uint32_t max_qp,
    uint32_t default_qp)
{
    OpenIMPT41RateController fresh;
    OpenIMPT41RateController next;
    OpenIMPT41RateControlPSelector *selector = &next.selector;
    OpenIMPT41RateControlPModelUpdater *updater = &next.updater;
    int16_t qp;
    size_t model;

    if (!controller || !controller->initialized)
        return openimp_t41_rate_controller_init(controller, bitrate, fps_num,
                                                fps_den, gop_length, min_qp,
                                                max_qp, default_qp);
    /* checks the values and works out the new targets */
    if (openimp_t41_rate_controller_init(&fresh, bitrate, fps_num, fps_den,
                                         gop_length, min_qp, max_qp,
                                         controller->current_qp) != 0)
        return -1;
    next = *controller;
    next.bitrate = bitrate;
    next.fps_num = fps_num;
    next.fps_den = fps_den;
    next.gop_length = gop_length;
    next.target_bits = fresh.target_bits;
    next.min_qp = min_qp;
    next.max_qp = max_qp;

    if (next.window.words[4] != fresh.window.words[4] ||
        next.window.words[3] != fresh.window.words[3]) {
        const int16_t low = (int16_t)(gop_length < 2u ? next.i_min_qp
                                                       : min_qp);
        const int16_t high = (int16_t)(gop_length < 2u ? next.i_max_qp
                                                        : max_qp);

        if (next.window.words[4] != fresh.window.words[4])
            selector->allocation_budget_bits = selector->residual_picture_bits;
        qp = selector->models.current_qp;
        /* from a QP outside the new range too; the range is applied below */
        if (openimp_t41_rate_control_search_qp(
                selector->residual_picture_bits, qp, next.target_bits,
                11225u, qp < low ? qp : low, qp > high ? qp : high,
                &qp) != 0)
            return -1;
        selector->models.current_qp = qp;
        updater->cumulative_qp = (uint32_t)qp;
        updater->completed_p_pictures = 1u;
        selector->residual_picture_bits = next.target_bits;
        openimp_t41_rate_control_window_retune(
            &next.window, fresh.window.words[2], fresh.window.words[3],
            fresh.window.words[4]);
        selector->threshold_span_bits = fresh.window.words[4];
        selector->history_target_bits =
            openimp_t41_rate_control_window_target(&next.window);
    }

    selector->min_qp = (int16_t)min_qp;
    selector->max_qp = (int16_t)max_qp;
    updater->baseline_min_qp = (int16_t)min_qp;
    updater->baseline_max_qp = (int16_t)max_qp;
    selector->start_qp = openimp_t41_rate_control_clamp_qp_signed(
        selector->start_qp, (int16_t)min_qp, (int16_t)max_qp);
    next.initial_i_qp = (uint32_t)selector->start_qp;
    next.initial_p_qp = openimp_t41_clamp_qp(next.initial_p_qp, min_qp,
                                             max_qp);
    qp = openimp_t41_rate_control_clamp_qp_signed(
        selector->models.current_qp, (int16_t)min_qp, (int16_t)max_qp);
    if (qp != selector->models.current_qp) {
        selector->models.current_qp = qp;
        for (model = 0u; model < 3u; ++model)
            selector->models.models[model] =
                fresh.selector.models.models[model];
        updater->feedback_model = fresh.updater.feedback_model;
        for (model = 0u; model < 3u; ++model)
            selector->models.models[model].qp =
                (uint16_t)next.initial_p_qp;
        updater->feedback_model.qp = (uint16_t)next.initial_p_qp;
        updater->feedback_reference_percent = 60u;
        updater->previous_completed_bits = next.target_bits;
        updater->last_picture_target_bits = next.target_bits;
        updater->baseline_ratio = 333u;
        selector->adaptive_model_bits = openimp_t41_initial_i_ratio(&next);
    }
    selector->gop_length = gop_length;
    selector->pictures_remaining =
        updater->gop_picture_count < gop_length
            ? gop_length - updater->gop_picture_count : 1u;
    next.current_qp = (uint32_t)selector->models.current_qp;
    *controller = next;
    return 0;
}

int openimp_t41_rate_controller_complete(
    OpenIMPT41RateController *controller, uint32_t completed_bits,
    int is_idr, const OpenIMPT41RateControlFeedback *feedback)
{
    OpenIMPT41RateControlFeedback effective_feedback;
    OpenIMPT41RateControlSelection selection;
    int32_t filler;
    uint32_t filler_bits;
    int result;

    if (!controller || !controller->initialized || !completed_bits)
        return -1;
    effective_feedback = feedback ? *feedback : controller->feedback;
    if (controller->bound_debt)
        openimp_t41_rate_control_bound_debt(&controller->window);
    /* The stream gets no filler NAL, but the controller has to count it like
     * the OEM: without it the history of a scene that cannot use its rate
     * grows until its 32-bit level wraps, and the QP jumps to the maximum
     * for minutes. */
    filler = openimp_t41_rate_control_filler(&controller->window,
                                             completed_bits);
    filler_bits = openimp_t41_rate_control_filler_bits(filler);
    /* o0OI 0xffb80: unless the picture overdraws the history, the QP
     * continues from the one it was coded with */
    controller->updater.coded_i_qp_valid = 0u;
    if (filler >= 0 && controller->used_qp_valid) {
        int32_t used = (int32_t)controller->used_qp;

        if (is_idr) {
            controller->updater.coded_i_qp = (int16_t)used;
            controller->updater.coded_i_qp_valid = 1u;
            used += (int32_t)controller->updater.feedback_model_bound_distance;
        }
        if (is_idr && controller->selector.gop_length < 2u)
            controller->selector.models.current_qp = (int16_t)used;
        else
            controller->selector.models.current_qp =
                openimp_t41_rate_control_clamp_qp_signed(
                    used, controller->selector.min_qp,
                    controller->selector.max_qp);
    }
    controller->used_qp_valid = 0u;
    controller->selector.steer_to_start =
        (uint8_t)openimp_t41_rate_control_steer_to_start(
            controller, &effective_feedback);
    if (is_idr && controller->selector.gop_length < 2u) {
        result = openimp_t41_rate_control_complete_intra_only(
            controller, completed_bits, filler_bits, &effective_feedback,
            &selection);
    } else if (filler_bits != 0u) {
        result = openimp_t41_rate_control_complete_filler(
            controller, completed_bits, filler_bits, is_idr,
            &effective_feedback, &selection);
    } else if (is_idr) {
        result = openimp_t41_rate_control_complete_idr_picture(
            &controller->window, &controller->selector,
            &controller->updater, completed_bits, &effective_feedback,
            1, &selection);
    } else {
        result = openimp_t41_rate_control_complete_p_picture(
            &controller->window, &controller->selector,
            &controller->updater, completed_bits, &effective_feedback,
            controller->ip_delta_auto, 1, &selection);
    }
    if (result != 0)
        return -1;
    if (is_idr && controller->selector.gop_length >= 2u)
        /* o1II: the I window, then the P window of the next picture */
        controller->selector.models.current_qp =
            openimp_t41_rate_control_clamp_qp_signed(
                openimp_t41_rate_control_clamp_qp_signed(
                    controller->selector.models.current_qp,
                    (int16_t)controller->i_min_qp,
                    (int16_t)controller->i_max_qp),
                controller->selector.min_qp, controller->selector.max_qp);

    controller->feedback = effective_feedback;
    controller->last_selection = selection;
    controller->current_qp =
        (uint32_t)controller->selector.models.current_qp;
    /* IMP_ENC_RC_OPT_SC_PREVENTION for a picture the encoder skipped (OEM
     * update argument 5, IiIo): +3 when it looks like a scene change, unless
     * SCN_CHG_RES is set and the QP is at or above its start.  The T41
     * OpenIMP encoder does not skip pictures.  What the bit does to coded
     * pictures: openimp_t41_rate_control_steer(). */
    if (!is_idr && feedback && (controller->rc_options & 0x10u) &&
        controller->picture_skipped &&
        (effective_feedback.field_20_percent >= 96u ||
         (effective_feedback.field_20_percent >= 86u &&
          effective_feedback.field_14_bit_percent < 70u)) &&
        !((controller->rc_options & 1u) &&
          controller->current_qp >= controller->initial_p_qp)) {
        uint32_t qp = controller->current_qp + 3u;

        if (qp > controller->max_qp)
            qp = controller->max_qp;
        controller->current_qp = qp;
        controller->selector.models.current_qp = (int16_t)qp;
        ++controller->scene_change_raises;
    }
    controller->smoothed_p_bits =
        controller->selector.models.models[1].bits;
    controller->virtual_buffer_bits =
        controller->selector.history_target_bits;
    ++controller->completed_pictures;
    if (!is_idr)
        ++controller->completed_p_pictures;
    return 0;
}

uint32_t openimp_t41_rate_controller_qp(
    const OpenIMPT41RateController *controller)
{
    return controller && controller->initialized
        ? controller->current_qp : 0u;
}

uint32_t openimp_t41_rate_control_ip_delta(int32_t configured,
                                           uint32_t gop_length)
{
    if (gop_length < 2u)
        return 0u;
    if (configured < 0)
        return 4u;
    return configured > 51 ? 51u : (uint32_t)configured;
}

uint32_t openimp_t41_rate_control_initial_p_qp(uint32_t initial_i_qp,
                                               uint32_t ip_delta,
                                               uint32_t min_qp,
                                               uint32_t max_qp)
{
    return openimp_t41_clamp_qp(initial_i_qp + ip_delta, min_qp, max_qp);
}

int openimp_t41_rate_controller_set_i_picture(
    OpenIMPT41RateController *controller, uint32_t ip_delta,
    uint32_t i_min_qp, uint32_t i_max_qp)
{
    if (!controller || !controller->initialized || ip_delta > 51u)
        return -1;
    if (i_min_qp > 51u)
        i_min_qp = 51u;
    if (i_max_qp > 51u)
        i_max_qp = 51u;
    if (i_min_qp > i_max_qp) {
        uint32_t swap = i_min_qp;

        i_min_qp = i_max_qp;
        i_max_qp = swap;
    }
    controller->ip_delta = ip_delta;
    if (!controller->ip_delta_auto) {
        int32_t delta = (int32_t)ip_delta - (int32_t)
            controller->updater.feedback_model_bound_distance;

        openimp_t41_rate_control_scale_ratio(
            &controller->selector.adaptive_model_bits, delta,
            controller->updater.feedback_model.scale);
        controller->updater.feedback_model_bound_distance = ip_delta;
    }
    controller->updater.feedback_min_qp = (int16_t)i_min_qp;
    controller->updater.feedback_max_qp = (int16_t)i_max_qp;
    controller->i_min_qp = i_min_qp;
    controller->i_max_qp = i_max_qp;
    return 0;
}

/* iIPDelta < 0: the delta starts at 4 and follows the intra share of the P
 * pictures (l1io 0x101d28, +0x199); a given delta stays as it is. */
void openimp_t41_rate_controller_set_auto_delta(
    OpenIMPT41RateController *controller, int automatic)
{
    if (controller)
        controller->ip_delta_auto = automatic != 0;
}

void openimp_t41_rate_controller_set_initial_i_qp(
    OpenIMPT41RateController *controller, uint32_t qp)
{
    if (!controller)
        return;
    controller->initial_i_qp = qp;
    controller->selector.start_qp = (int16_t)qp;
}

void openimp_t41_rate_controller_set_options(
    OpenIMPT41RateController *controller, uint32_t rc_options)
{
    if (!controller)
        return;
    controller->rc_options = rc_options;
    controller->selector.i_qp_from_model = (rc_options & 5u) != 1u;
}

void openimp_t41_rate_controller_note_picture(
    OpenIMPT41RateController *controller, uint32_t used_qp)
{
    if (!controller || !controller->initialized || used_qp > 51u)
        return;
    controller->used_qp = used_qp;
    controller->used_qp_valid = 1u;
}

static int16_t openimp_t41_model_qp_for(
    const OpenIMPT41RateControlModel *model, uint32_t target_bits,
    uint32_t min_qp, uint32_t max_qp)
{
    int16_t model_qp = openimp_t41_rate_control_clamp_qp_signed(
        model->qp, (int16_t)min_qp, (int16_t)max_qp);
    int16_t selected = model_qp;

    if (openimp_t41_rate_control_search_qp(
            model->bits, model_qp, target_bits, model->scale,
            (int16_t)min_qp, (int16_t)max_qp, &selected) != 0)
        return model_qp;
    return selected;
}

/* OEM getPictureQP iIIo (0x1014d4) */
uint32_t openimp_t41_rate_controller_picture_qp(
    const OpenIMPT41RateController *controller, int is_idr)
{
    const OpenIMPT41RateControlModel *model;
    uint32_t min_qp;
    uint32_t max_qp;
    int32_t qp;
    int32_t budget;
    int64_t window_bits;

    if (!controller || !controller->initialized)
        return 0u;
    model = is_idr ? &controller->updater.feedback_model
                   : &controller->selector.models.models[1];
    min_qp = is_idr ? controller->i_min_qp : controller->min_qp;
    max_qp = is_idr ? controller->i_max_qp : controller->max_qp;
    qp = (int32_t)controller->current_qp;
    /* eRcOptions: (options & 5) != 1 (SCN_CHG_RES clear or STATIC_SCENE
     * set) takes the I QP from the I model (+408): the larger of the mean P
     * QP since the last IDR (+ the P-size ratio) and the QP the I model
     * needs for 3/4 of min(CPB, GOP budget), plus the delta. */
    if (is_idr && controller->selector.i_qp_from_model && model->bits &&
        controller->gop_length >= 2u) {
        uint32_t count = controller->updater.completed_p_pictures;
        uint32_t last_target = controller->updater.last_picture_target_bits;
        uint32_t p_bits = controller->selector.models.models[1].bits;
        uint64_t cap = controller->window.words[0];
        uint64_t gop_bits = (uint64_t)controller->gop_length *
                            controller->target_bits;
        int32_t mean;
        int32_t needed;

        if (!count)
            count = 1u;
        mean = (int32_t)((controller->updater.cumulative_qp + count / 2u) /
                         count);
        if (last_target && last_target < p_bits) {
            uint32_t ratio = p_bits / last_target;

            mean += ratio > 51u ? 51 : (int32_t)ratio;
        }
        if (gop_bits < cap)
            cap = gop_bits;
        needed = openimp_t41_model_qp_for(
                     model, (uint32_t)(cap * 75u / 100u), min_qp, max_qp) +
                 (int32_t)controller->updater.feedback_model_bound_distance;
        qp = mean < needed ? needed : mean;
    }
    if (is_idr)
        qp -= (int32_t)controller->updater.feedback_model_bound_distance;
    /* Buffer guard: when the model of the picture type predicts more than
     * 3/4 of the bitrate-history room (lI1i), raise the QP until it fits. */
    window_bits = openimp_t41_rate_control_window_target(&controller->window);
    budget = (int32_t)((window_bits * 3) / 4);
    if (model->bits && budget > 0 && qp < (int32_t)max_qp) {
        uint32_t predicted = 0u;
        int32_t steps = (int32_t)max_qp - (int32_t)model->qp;

        if (steps < 0)
            steps = -steps;
        if (openimp_t41_rate_control_predict_bits(
                model->bits, model->qp, (uint16_t)(qp < 0 ? 0 : qp),
                model->scale, steps, &predicted) == 0 &&
            (uint32_t)budget < predicted)
            qp = openimp_t41_model_qp_for(model, (uint32_t)budget, min_qp,
                                          max_qp);
    }
    return (uint32_t)openimp_t41_rate_control_clamp_qp_signed(
        qp, (int16_t)min_qp, (int16_t)max_qp);
}
