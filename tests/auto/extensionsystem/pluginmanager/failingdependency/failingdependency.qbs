import qbs

Project {
    name: "ExtensionSystem failing dependency plugins autotests"
    references: [
        "dependent/dependent.qbs",
        "failing/failing.qbs"
    ]
}
