using System;
using System.Collections.Generic;

public class P {
    public static void Main() {
        var def = typeof(List<>);
        var closed = typeof(List<short>);
        var closed2 = typeof(List<int>);
        Console.WriteLine("closed~closed2=" + closed.IsEquivalentTo(closed2));
        Console.WriteLine("closed~closed=" + closed.IsEquivalentTo(typeof(List<short>)));
        Console.WriteLine("def~def=" + def.IsEquivalentTo(typeof(List<>)));
    }
}
