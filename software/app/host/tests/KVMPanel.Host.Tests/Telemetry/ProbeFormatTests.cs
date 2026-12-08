using System.Text;
using KVMPanel.Host.Core.Telemetry;

namespace KVMPanel.Host.Tests.Telemetry;

public class ProbeFormatTests
{
    // Expected strings are C printf("%.10g") output (no exact binary ties, where C runtimes may differ).
    [Theory]
    [InlineData(1e10, "1e+10")]
    [InlineData(120.3555328, "120.3555328")]
    [InlineData(0.0001234, "0.0001234")]
    [InlineData(0.00001234, "1.234e-05")]
    [InlineData(32.86501376123, "32.86501376")]
    [InlineData(-3.5, "-3.5")]
    [InlineData(237.402, "237.402")]
    [InlineData(1e-300, "1e-300")]
    [InlineData(123456789012.0, "1.23456789e+11")]
    [InlineData(0.5, "0.5")]
    [InlineData(100.0, "100")]
    [InlineData(4300.0, "4300")]
    [InlineData(2.5e-5, "2.5e-05")]
    [InlineData(1.7976931348623157e308, "1.797693135e+308")]
    [InlineData(0.30000000000000004, "0.3")]
    [InlineData(99999.999995, "100000")]
    [InlineData(9999999999.9, "1e+10")]
    [InlineData(5e-324, "4.940656458e-324")]
    [InlineData(0.0, "0")]
    [InlineData(-0.0, "-0")]
    public void FormatsLikePrintfG10(double value, string expected) => Assert.Equal(expected, Probe.FormatG10(value));

    [Fact]
    public void EscapesJsonStringsLikePrintJsonString()
    {
        var text = new StringBuilder();
        Probe.AppendJsonString(text, "a\"b\\c\u0001\n\u001f\u007f内存 é");
        Assert.Equal("\"a\\\"b\\\\c\\u0001\\u000a\\u001f\u007f内存 é\"", text.ToString());
    }

    [Fact]
    public void FormatsTheWholeProbeDocument()
    {
        var sample = new Sample();
        sample.Begin(false);
        sample.Put("cpu.load", "", 12.5);
        sample.DeviceMetric("gpu", 0x72bc068e33b48752, "mem_junction", "NVIDIA GeForce RTX 5090", 50);
        sample.DeviceMetric("gpu", 0x72bc068e33b48752, "hotspot", "NVIDIA GeForce RTX 5090", double.NaN);
        sample.Put("net.1.rx_link", "Q\"x", 1e10);
        sample.HotspotAccessDenied = true;
        sample.End();
        Assert.Equal(
            "{\"hotspot_devices\":0,\"memory_junction_devices\":1,\"hotspot_access_denied\":true,\"ryzen_access_denied\":false,\"metrics\":[" +
            "{\"id\":\"cpu.load\",\"device\":\"\",\"value\":12.5}," +
            "{\"id\":\"gpu.72bc068e33b48752.mem_junction\",\"device\":\"NVIDIA GeForce RTX 5090\",\"value\":50}," +
            "{\"id\":\"gpu.72bc068e33b48752.hotspot\",\"device\":\"NVIDIA GeForce RTX 5090\",\"value\":null}," +
            "{\"id\":\"net.1.rx_link\",\"device\":\"Q\\\"x\",\"value\":1e+10}]}\r\n",
            Probe.Format(sample));
    }

    [Fact]
    public void EmptyProbeDocument()
    {
        Assert.Equal("{\"hotspot_devices\":0,\"memory_junction_devices\":0,\"hotspot_access_denied\":false,\"ryzen_access_denied\":false,\"metrics\":[]}\r\n",
                     Probe.Format(new Sample()));
    }
}
