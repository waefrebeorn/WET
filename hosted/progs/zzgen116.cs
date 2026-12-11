using System;
using System.Reflection;
using System.Reflection.Emit;
class P {
    static void Main() {
        var an = new AssemblyName("DynAsm");
        AssemblyBuilder ab = AppDomain.CurrentDomain.DefineDynamicAssembly(an, AssemblyBuilderAccess.Run);
        ModuleBuilder mb = ab.DefineDynamicModule("DynAsm", true);
        TypeBuilder tb = mb.DefineType("MyDel", TypeAttributes.Class | TypeAttributes.Public | TypeAttributes.Sealed | TypeAttributes.AnsiClass | TypeAttributes.AutoClass, typeof(MulticastDelegate));
        ConstructorBuilder cb = tb.DefineConstructor(MethodAttributes.Public, CallingConventions.Standard, new Type[] { typeof(object), typeof(IntPtr) });
        cb.SetImplementationFlags(MethodImplAttributes.Runtime | MethodImplAttributes.Managed);
        MethodBuilder inv = tb.DefineMethod("Invoke", MethodAttributes.Public | MethodAttributes.HideBySig | MethodAttributes.NewSlot | MethodAttributes.Virtual, typeof(object), new Type[] { typeof(object), typeof(int).MakeByRefType() });
        inv.SetImplementationFlags(MethodImplAttributes.Runtime | MethodImplAttributes.Managed);
        Type t = tb.CreateType();
        Console.WriteLine("base=" + t.BaseType);
        Console.WriteLine("isdel=" + typeof(Delegate).IsAssignableFrom(t));
        MethodInfo mi = t.GetMethod("Invoke");
        Console.WriteLine("invoke=" + (mi == null ? "null" : mi.ReturnType.Name + "/" + mi.GetParameters().Length + "/" + mi.GetParameters()[1].ParameterType));
    }
}
