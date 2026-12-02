using System;
using System.Reflection;
/* A MethodInfo is a metadata ROW: the name, the flags and the parameter range all come from the
 * image, and a ParameterInfo is a Param row. GetMethod reaches the runtime's GetMethodImpl, which
 * has no IL body -- this is the intrinsic that answers it by searching the type's MethodDefs. */
class T {
  int prop;
  public int Prop { get { return prop; } set { prop = value; } }
  public void One(int a) { }
  static void Two(string s, object o) { }
  void Three() { }
}
class P {
  static void Main() {
    MethodInfo m = typeof(T).GetMethod("set_Prop");
    Console.WriteLine(m.Name + " " + m.GetParameters().Length + " " + m.GetParameters()[0].Name);
    Console.WriteLine(m.GetParameters()[0].Position);
    MethodInfo one = typeof(T).GetMethod("One");
    Console.WriteLine(one.Name + " " + one.GetParameters()[0].Name + " "
                      + ((one.Attributes & MethodAttributes.Public) != 0));
    MethodInfo two = typeof(T).GetMethod("Two", BindingFlags.NonPublic | BindingFlags.Static);
    Console.WriteLine(two.Name + " " + two.GetParameters().Length + " "
                      + ((two.Attributes & MethodAttributes.Static) != 0));
    MethodInfo none = typeof(T).GetMethod("Missing");
    Console.WriteLine(none == null);
    string[] n = { "n1", "n2" };
    Console.WriteLine(string.Join("", string.Join(",", new string[] {
        typeof(T).GetMethod("Two", BindingFlags.NonPublic | BindingFlags.Static).GetParameters()[0].Name,
        typeof(T).GetMethod("Two", BindingFlags.NonPublic | BindingFlags.Static).GetParameters()[1].Name })));
    Console.WriteLine(n.Length);
  }
}
