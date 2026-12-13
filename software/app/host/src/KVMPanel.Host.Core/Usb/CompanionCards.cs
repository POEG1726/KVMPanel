// Port of pc-telemetry companion_cards.c: dashboard.publish with applications, AI quota, media and local LLM,
// and the once-only media_action/llm_action handling.

using System.Text.Json.Nodes;

namespace KVMPanel.Host.Core.Usb;

internal sealed class CompanionCards(IHostContext context, Func<long> now, Func<bool> companionPending)
{
    // A 24 KiB cover is 32 KiB as base64. Publishes over 16 KiB take seconds on the stop-and-wait HID lane.
    private const int SampleMs = 1000, QuotaRefreshMs = 45000, MediaRefreshMs = 5000,
                      MediaActionCacheMs = 10000, CoverBase64Max = 32768, ApplicationLimit = 24,
                      ExchangeMs = 6000, LargeExchangeMs = 10000;
    private const double MaxSafeInteger = 9007199254740992.0;

    // Used only by the transmit thread.
    private long nextSample, nextQuota, nextMedia, nextHardware, actionAt, llmActionAt;
    private bool haveQuota, haveMedia, haveHardware;
    // A kvmd older than the hardware field refuses the whole publish; leave the field out until the next attach.
    private bool hardwareRefused;
    private JsonNode? lastQuota, lastMedia, lastHardware;
    private double handledAction, acknowledgedAction, handledLlm, acknowledgedLlm;
    // Track whose cover did not get through: an older kvmd refuses large requests, so do not retry it every second.
    private string? failedCoverId;

    public void Detach()
    {
        lastQuota = lastMedia = lastHardware = null;
        failedCoverId = null;
        haveQuota = haveMedia = haveHardware = hardwareRefused = false;
        nextSample = nextQuota = nextMedia = nextHardware = 0;
    }

    public long Deadline => nextSample;

    /// <summary>Send cover bytes alongside metadata only when the track or cover changes.</summary>
    private JsonNode? MediaPayload(JsonNode? media)
    {
        var payload = media?.DeepClone();
        var id = CJson.StringItem(media, "id");
        var previousId = haveMedia ? CJson.StringItem(lastMedia, "id") : null;
        var cover = CJson.StringItem(media, "cover");
        var previousCover = haveMedia ? CJson.StringItem(lastMedia, "cover") : null;
        if ((cover != null && System.Text.Encoding.UTF8.GetByteCount(cover) > CoverBase64Max) ||
            (id != null && id == failedCoverId) ||
            (id != null && previousId != null && cover != null && previousCover != null &&
             id == previousId && cover == previousCover))
            (payload as JsonObject)?.Remove("cover");
        return payload;
    }

    private static bool WholeId(double value) => value > 0 && value < MaxSafeInteger && value == Math.Floor(value);

    /// <summary>Consume a media command once even if its acknowledgement was lost.</summary>
    private bool Published(JsonNode? reply, long time)
    {
        bool ok = CJson.IsTrue(reply, "ok");
        if (CJson.StringItem(reply, "error") == "unknown_method")
            nextSample = time + 30000;
        if (ok)
        {
            acknowledgedAction = 0;
            var data = CJson.Item(reply, "data");
            var action = CJson.StringItem(data, "media_action");
            double command = CJson.NumberItem(data, "media_action_id");
            if (action is "previous" or "toggle" or "next" && WholeId(command))
            {
                if (command != handledAction || time - actionAt >= MediaActionCacheMs)
                {
                    context.MediaAction(action);
                    handledAction = command;
                    actionAt = time;
                }
                acknowledgedAction = command;
            }
            // Same once-only rule for the Basalt start/load button.
            acknowledgedLlm = 0;
            double llmId = CJson.NumberItem(data, "llm_action_id");
            var llmAction = CJson.StringItem(data, "llm_action");
            if (llmAction is "start" or "load" && WholeId(llmId))
            {
                if (llmId != handledLlm || time - llmActionAt >= MediaActionCacheMs)
                {
                    context.LlmAction(llmAction);
                    handledLlm = llmId;
                    llmActionAt = time;
                }
                acknowledgedLlm = llmId;
            }
        }
        return ok;
    }

    /// <summary>Build the dashboard.publish message: data first, then method and the acknowledgements.</summary>
    internal JsonObject Message(long time, JsonNode? quota, JsonNode? apps, JsonNode? media, JsonNode? llm,
                                out bool quotaDue, out bool mediaDue) =>
        Message(time, quota, apps, media, llm, null, out quotaDue, out mediaDue, out _);

    /// <summary>The same with the hardware names, sent on the quota schedule (kvmd keeps both for 75 s).</summary>
    internal JsonObject Message(long time, JsonNode? quota, JsonNode? apps, JsonNode? media, JsonNode? llm,
                                JsonNode? hardware, out bool quotaDue, out bool mediaDue, out bool hardwareDue)
    {
        quotaDue = time >= nextQuota || !haveQuota || !CJson.Equal(quota, lastQuota);
        mediaDue = time >= nextMedia || !haveMedia || !CJson.Equal(media, lastMedia);
        hardwareDue = hardware != null && !hardwareRefused &&
                      (time >= nextHardware || !haveHardware || !CJson.Equal(hardware, lastHardware));
        var data = new JsonObject();
        var message = new JsonObject { ["data"] = data, ["method"] = "dashboard.publish" };
        if (mediaDue)
            data["media"] = MediaPayload(media);
        if (quotaDue)
            data["quotas"] = quota?.DeepClone();
        if (hardwareDue)
            data["hardware"] = hardware!.DeepClone();
        if (acknowledgedAction != 0)
            message["media_ack"] = acknowledgedAction;
        if (acknowledgedLlm != 0)
            message["llm_ack"] = acknowledgedLlm;
        var applications = apps?.DeepClone();
        if (applications is JsonArray list)
            while (list.Count > ApplicationLimit)
                list.RemoveAt(list.Count - 1);
        data["applications"] = applications;
        data["llm"] = llm?.DeepClone();
        return message;
    }

    /// <summary>Publish one card update and handle queued media controls on the transmit thread.</summary>
    public UsbResult Tick(UsbLink link, WaitHandle cancel)
    {
        long time = now();
        if (time < nextSample || companionPending())
            return UsbResult.Ok;
        nextSample = time + SampleMs;
        var quota = context.Quota();
        var apps = context.Applications();
        var media = context.Media()?.DeepClone();
        var llm = context.Llm();
        var hardware = context.Hardware();
        var message = Message(time, quota, apps, media, llm, hardware, out bool quotaDue, out bool mediaDue,
                              out bool hardwareDue);
        var data = (JsonObject)message["data"]!;

        var wire = CJson.Print(message);
        if (wire.Length > UsbLink.RequestLimit)
        {
            (data["media"] as JsonObject)?.Remove("cover");
            (media as JsonObject)?.Remove("cover");
            wire = CJson.Print(message);
        }
        var coverId = (data["media"] as JsonObject)?.ContainsKey("cover") == true
            ? CJson.StringItem(data["media"], "id") : null;
        var result = UsbResult.Ok;
        if (wire.Length <= UsbLink.RequestLimit && !companionPending())
        {
            int timeout = wire.Length > UsbLink.ReplyLimit ? LargeExchangeMs : ExchangeMs;
            result = BoardSession.Exchange(link, wire, out var reply, cancel, timeout);
            long after = now();
            if (nextSample <= after)
                nextSample = after + 50;
            bool published = result == UsbResult.Ok && Published(reply, after);
            if (!published && hardwareDue && CJson.StringItem(reply, "error") == "invalid_dashboard_data")
                hardwareRefused = true;
            if (!published && coverId != null)
                failedCoverId = coverId;
            if (published)
            {
                if (quotaDue && data.ContainsKey("quotas"))
                {
                    lastQuota = quota?.DeepClone();
                    haveQuota = true;
                    nextQuota = after + QuotaRefreshMs;
                }
                if (hardwareDue)
                {
                    lastHardware = hardware?.DeepClone();
                    haveHardware = true;
                    nextHardware = after + QuotaRefreshMs;
                }
                if (mediaDue && data.ContainsKey("media"))
                {
                    lastMedia = media;
                    haveMedia = true;
                    nextMedia = after + MediaRefreshMs;
                }
            }
        }
        return result;
    }
}
