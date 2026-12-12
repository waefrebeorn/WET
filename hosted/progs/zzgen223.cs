using System;
using System.Reflection;
class C {
    public int F;
    public int P { get { return 1; } }
    public C() {}
    public void M() {}
    static void Main() {
        Console.WriteLine("type tok=0x{0:X8}", typeof(int).MetadataToken);
        Console.WriteLine("open tok=0x{0:X8}", typeof(System.Nullable<>).MetadataToken);
        Console.WriteLine("arr tok=0x{0:X8}", typeof(int[]).MetadataToken);
        Console.WriteLine("mdarr tok=0x{0:X8}", typeof(int[,]).MetadataToken);
        Type ga = typeof(System.Nullable<>).GetGenericArguments()[0];
        Console.WriteLine("ga tok=0x{0:X8}", ga.MetadataToken);
        MethodInfo m = typeof(C).GetMethod("M");
        Console.WriteLine("meth tok=0x{0:X8} name={1}", m.MetadataToken, m.Name);
        ConstructorInfo c = typeof(C).GetConstructor(Type.EmptyTypes);
        Console.WriteLine("ctor tok=0x{0:X8}", c.MetadataToken);
        FieldInfo f = typeof(C).GetField("F");
        Console.WriteLine("field tok=0x{0:X8}", f.MetadataToken);
        PropertyInfo p = typeof(C).GetProperty("P");
        Console.WriteLine("prop tok=0x{0:X8}", p.MetadataToken);
        MethodInfo ma = typeof(int[]).GetMethod("GetLength");
        Console.WriteLine("arrmeth tok=0x{0:X8} rt={1}", ma == null ? -1 : ma.MetadataToken, ma == null ? "null" : ma.ReflectedType.ToString());
    }
}
