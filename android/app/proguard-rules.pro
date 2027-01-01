# The native part calls this one by name.
-keep class ph.fluidmotion.app.Engine { *; }
-keep interface ph.fluidmotion.app.Engine$Progress { *; }
-keep class * implements ph.fluidmotion.app.Engine$Progress { boolean report(long, long, double, double); }
