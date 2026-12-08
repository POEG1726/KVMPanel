using System.Text.Json.Nodes;
using KVMPanel.Host.Core.Usb;

namespace KVMPanel.Host.Tests.Usb;

/// <summary>The wire JSON must match cJSON_PrintUnformatted byte for byte.</summary>
public class CJsonTests
{
    [Theory]
    [InlineData(5.0, "5")]
    [InlineData(-0.0, "0")]
    [InlineData(0.1, "0.1")]
    [InlineData(1.0 / 3, "0.33333333333333331")]
    [InlineData(3e9, "3000000000")]
    [InlineData(1e20, "1e+20")]
    [InlineData(-2147483648.0, "-2147483648")]
    [InlineData(2147483647.5, "2147483647.5")]
    [InlineData(1.5e-7, "1.5e-07")]
    [InlineData(double.NaN, "null")]
    public void NumbersMatchCJson(double value, string text) => Assert.Equal(text, CJson.Number(value));

    [Fact]
    public void StringsEscapeOnlyWhatCJsonEscapes() =>
        Assert.Equal("\"a\\\"b\\\\\\n\\t\\u0001é/<>&😀\"", CJson.PrintString(JsonValue.Create("a\"b\\\n\t\u0001é/<>&😀")));

    [Fact]
    public void ObjectsAndArraysAreUnformatted()
    {
        var node = JsonNode.Parse("{ \"b\" : [ 1 , 2.50, true, null, {} , [] ], \"a\": \"x\" }");
        Assert.Equal("{\"b\":[1,2.5,true,null,{},[]],\"a\":\"x\"}", CJson.PrintString(node));
    }

    [Fact]
    public void CompareIgnoresKeyOrderAndNumberSpelling()
    {
        Assert.True(CJson.Equal(JsonNode.Parse("{\"a\":1,\"b\":[true,null]}"), JsonNode.Parse("{\"b\":[true,null],\"a\":1.0}")));
        Assert.False(CJson.Equal(JsonNode.Parse("{\"a\":1}"), JsonNode.Parse("{\"a\":1,\"b\":2}")));
        Assert.False(CJson.Equal(JsonNode.Parse("[1,2]"), JsonNode.Parse("[2,1]")));
        Assert.True(CJson.Equal(null, null));
        Assert.False(CJson.Equal(null, JsonNode.Parse("false")));
    }

    [Fact]
    public void NonFiniteAndIntegerValuesPrintLikeCJson() =>
        Assert.Equal("{\"nan\":null,\"inf\":null,\"int\":7,\"long\":3000000000,\"float\":0.25}",
                     CJson.PrintString(new JsonObject
                     {
                         ["nan"] = double.NaN, ["inf"] = double.PositiveInfinity, ["int"] = 7, ["long"] = 3000000000L,
                         ["float"] = 0.25f,
                     }));

    [Fact]
    public void ParseStopsAtNulAndRejectsTrailingText()
    {
        Assert.NotNull(CJson.Parse("{\"ok\":true}\0garbage"u8));
        Assert.Null(CJson.Parse("{\"ok\":true} x"u8));
        Assert.Null(CJson.Parse("{"u8));
    }
}
