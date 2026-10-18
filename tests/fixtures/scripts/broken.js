order.push("broken-start");
function explode() {
    throw new Error("boom from broken.js");
}
explode();
