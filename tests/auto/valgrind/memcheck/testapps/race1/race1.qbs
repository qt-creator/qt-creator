import qbs
import "../testapp.qbs" as TestApp

TestApp { testName: "race1"; cpp.driverFlags: base.concat(["-pthread"]) }
