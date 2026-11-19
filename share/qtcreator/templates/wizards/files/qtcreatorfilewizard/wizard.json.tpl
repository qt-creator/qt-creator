{
    "version": 1,
    "supportedProjectTypes": [ ],
    "id": "%{Id}",
    "category": "%{Category}",
    "trDescription": %{JsonDescription},
    "trDisplayName": %{JsonDisplayName},
    "trDisplayCategory": %{JsonDisplayCategory},
    "iconText": "%{Extension}",
    "platformIndependent": true,
    "enabled": "%\{JS: isPluginRunning('texteditor')}",

    "options": [
        { "key": "FileName", "value": "%\{JS: Util.fileName(value('TargetPath'), '%{Extension}')}" }
    ],

    "pages" :
    [
        {
            "trDisplayName": "Location",
            "trShortTitle": "Location",
            "typeId": "File"
        },
        {
            "trDisplayName": "Project Management",
            "trShortTitle": "Summary",
            "typeId": "Summary"
        }
    ],
    "generators" :
    [
        {
            "typeId": "File",
            "data":
            {
                "source": "%{TemplateFileName}",
                "target": "%\{FileName}",
                "openInEditor": true
            }
        }
    ]
}
