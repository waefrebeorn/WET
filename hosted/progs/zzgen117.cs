using System;
using System.Reflection;
delegate int D(ref int i);
class P {
    static void Main() {
        MethodInfo mi = typeof(D).GetMethod("Invoke");
        ParameterInfo pi = mi.GetParameters()[0];
        Console.WriteLine("pt=" + pi.ParameterType);
        Console.WriteLine("full=" + pi.ParameterType.FullName);
        Console.WriteLine("isbyref=" + pi.ParameterType.IsByRef);
        Console.WriteLine("elem=" + pi.ParameterType.GetElementType());
        int v = 3;
        D d = (ref int l) => { l = 9; return 4; };
        int r = d(ref v);
        Console.WriteLine("r=" + r + " v=" + v);
    }
}
