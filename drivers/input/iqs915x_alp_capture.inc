/* SPDX-License-Identifier: MIT */

#define IQS915X_ALP_CHANNEL_COUNT 0x10B4
#define IQS915X_ALP_SAMPLE_PERIOD_MS 120
#define IQS915X_ALP_CAPTURE_LIMIT_MS 20000

int iqs915x_alp_capture_start(const struct device *dev,
                              const struct iqs915x_alp_capture_callbacks *callbacks)
{
  if (!dev || !callbacks || !callbacks->keep_recording || !callbacks->sample ||
      !callbacks->complete || !device_is_ready(dev)) return -EINVAL;
  if (k_is_in_isr()) return -EWOULDBLOCK;

  struct iqs915x_data *d = dev->data;
  if (atomic_get(&d->lifecycle) != IQS915X_READY) return -ENODEV;
  if (atomic_get(&d->pm_suspended)) return -EACCES;
  if (k_mutex_lock(&d->channel_lock, K_NO_WAIT)) return -EBUSY;
  int rc = 0;
  if (atomic_get(&d->diagnostic_job) || d->channel_snapshot.status == -EINPROGRESS) {
    rc = -EBUSY;
  } else {
    d->alp_capture = *callbacks;
    d->channel_requested_generation = iqs915x_request_generation(d);
    atomic_set(&d->diagnostic_job, IQS915X_DIAG_ALP);
    atomic_set(&d->channel_pending, 1);
    k_sem_give(&d->rdy_sem);
  }
  k_mutex_unlock(&d->channel_lock);
  return rc;
}

static int alp_capture_valid(struct iqs915x_data *d)
{
  if (atomic_get(&d->lifecycle) != IQS915X_READY) return -EIO;
  if (atomic_get(&d->pm_suspended) ||
      d->channel_requested_generation != iqs915x_request_generation(d)) return -ECANCELED;
  return d->alp_capture.keep_recording() ? 1 : 0;
}

static void alp_capture_sample(struct iqs915x_data *d, struct iqs915x_alp_sample *sample)
{
  sample->error = iqs915x_read_reg16(d->dev, IQS915X_INFO_FLAGS, &sample->info);
  sample->info_ms = k_uptime_get_32();
  if (sample->error) return;
  if (sample->info == 0xEEEE || (sample->info & IQS915X_SHOW_RESET)) {
    sample->error = -EIO;
    return;
  }
  if ((sample->info & IQS915X_CHARGING_MODE_MASK) != IQS915X_MODE_LP1) {
    sample->error = -EAGAIN;
    return;
  }
  if (alp_capture_valid(d) <= 0) {
    sample->error = -ECANCELED;
    return;
  }
  /* One STOP per read. The 0x10B4 block includes Count, LTA and 13 engines. */
  k_sleep(K_MSEC(1));
  uint8_t data[2 * (2 + IQS915X_ALP_ENGINES)];
  sample->error = iqs915x_read_block(d->dev, IQS915X_ALP_CHANNEL_COUNT, data, sizeof(data));
  sample->count_ms = k_uptime_get_32();
  if (sample->error) return;
  sample->count = iqs_channel_u16(data);
  sample->lta = iqs_channel_u16(data + 2);
  if (sample->count == 0xEEEE && sample->lta == 0xEEEE) {
    sample->error = -EIO;
    return;
  }
  for (unsigned i = 0; i < IQS915X_ALP_ENGINES; i++)
    sample->individual[i] = iqs_channel_u16(data + 4 + 2 * i);
}

static void iqs915x_alp_capture_execute(struct iqs915x_data *d)
{
  int valid = alp_capture_valid(d);
  int status = valid < 0 ? valid : 0;
  int restore = 0;
  if (valid > 0) {
    atomic_set(&d->channel_running, 1);
    atomic_clear(&d->output_enabled);
    d->enabled = false;
    iqs915x_reset_input_session(d);
    iqs915x_begin_mode(d, IQS915X_MODE_LP1, false);
    status = diagnostic_mode_finish(d, k_uptime_get() + 3000);
    if (!status) d->ic_suspended = false;
    int64_t deadline = k_uptime_get() + IQS915X_ALP_CAPTURE_LIMIT_MS;
    unsigned read_failures = 0;
    while (!status && k_uptime_get() < deadline && (valid = alp_capture_valid(d)) > 0) {
      int64_t next = k_uptime_get() + IQS915X_ALP_SAMPLE_PERIOD_MS;
      struct iqs915x_alp_sample sample = {0};
      /* Ensure a fresh window after the mode confirmation or prior read. */
      if (k_uptime_get() <= d->comm_completed_ms) k_sleep(K_MSEC(1));
      alp_capture_sample(d, &sample);
      d->alp_capture.sample(&sample);
      if (sample.error) {
        if (++read_failures >= 3) status = sample.error;
      } else {
        read_failures = 0;
      }
      if (!status && next > k_uptime_get())
        k_sleep(K_MSEC(next - k_uptime_get()));
    }
    if (!status && valid < 0) status = valid;
    if (atomic_get(&d->lifecycle) == IQS915X_READY) {
      d->applied_generation = iqs915x_request_generation(d) - 1;
      iqs915x_apply_pending_power_request(d);
      restore = diagnostic_mode_finish(d, k_uptime_get() + 3000);
      if (!restore && d->applied_generation != iqs915x_request_generation(d)) restore = -EIO;
      if (restore) iqs915x_runtime_reset(d, "alp-capture-restore");
    } else {
      restore = -EIO;
    }
  }

  k_mutex_lock(&d->channel_lock, K_FOREVER);
  atomic_clear(&d->diagnostic_job);
  atomic_clear(&d->channel_running);
  d->alp_capture.complete(status, restore);
  k_mutex_unlock(&d->channel_lock);
}
